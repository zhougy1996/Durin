# Mona Style Architecture Refactoring Plan

Summary: Replace Mona's fixed palette and styled widget inheritance with named Slate-style sets and direct controls in one workspace-wide migration.

Last reviewed: 2027-01-01

Status: Completed
Completed: 2027-01-01

## Current Status

Stage 1 passed its style migration gates on 2027-01-01. MonaCore owns [named revisions, typed lookup and registration](../Runtime/Application/MonaWidgets.md#named-style-revisions). Mona supplies [CoreStyle](../Runtime/Application/MonaWidgets.md#corestyle-defaults). [Named styles](../Runtime/Application/MonaWidgets.md#selecting-named-styles) drive widgets, editor surfaces and independent game roots. The palette and all 27 styled bases are gone.

### Final verification

Tested `37061befee` plus the Sandbox module and test changes in this completion commit. Win64 Debug DurinEditor built `all` and Win64 Debug DurinGame built `Launch Sandbox` (local log prefixes `20270101-060042` and `20270101-060047`). These were incremental builds. The final changes touch only Sandbox, tests and documentation. The editor translation units, headers, shared PCH and compiler settings from the [migration measurements](#migration-measurements) are unchanged, so those captures and header probes still apply.

- SandboxGameplayTests, ViewportTests and EditorShellTests passed in full (`20270101-060003`). Sandbox now registers its own child revision, paints the HUD with feature-only brushes and unregisters on shutdown while an existing reader retains the revision. A property slider continued dragging across a visible theme change, kept capture and cancelled without an undo entry. A preview left the registered editor theme intact. The application publisher replaced its own revision and removed it at shutdown.
- MonaViewportTests passed the host style, theme, brush, artwork and surface selection (`20270101-060032`). A measured label retained its measure count after a tint change and measured again when clearing a pin exposed a different font size. MonaCoreBoundaryTests passed `FMonaStyleSetTests.*` (`20270101-060037`). The remaining unchanged consumers retain the coverage below.
- The full rerun of MonaViewportTests, MonaCoreBoundaryTests and MaterialEditorInteractionTests (`20270101-060101`) passed 247 cases and reproduced only the three baseline failures listed below. They concern missing viewport quad placement, drag feedback after drop and material override restoration. They remain unresolved outside the style acceptance selection. No failing case was deleted or disabled.

### Workspace migration evidence

At `8adc298d7a` plus the workspace migration, Win64 Debug DurinEditor built `all` and DurinGame built `Launch Sandbox`. The editor preset also compiled EditorGridVulkanTests, PythonScriptPanelTests, MaterialSceneTests, MaterialEditingSessionTests, StaticMeshMaterialTests, EditorShellDesktopTests and StaticMeshSceneTests. Local build log prefixes are `20270101-054335`, `20270101-054403` and `20270101-054839`. All 16 standalone control probes passed again without a PCH. Neither label nor button pulled in list, combo, text editing, menu anchor or input method headers.

The editor test selection at `20270101-054820` passed MonaHeadlessTests, MonaTextInputTests, ViewportTests, EditorShellTests, SandboxGameplayTests, EditorPropertyTests, AssetEditorFamilyTests, ContentBrowserWorkflowTests, SplineTests and EditorHostToolTests. Three targets each retained one baseline failure, reproduced individually at `054907`, `054911` and `054916`.

- MonaViewportTests failed `FMonaControls.ComplexAndOversizedRunsPreserveCoverageAndRecover`.
- MonaCoreBoundaryTests failed `FMonaRetainedTests.DragTransfersCaptureAndBubblesAcrossTheLiveHitPath`.
- MaterialEditorInteractionTests failed `FMaterialPropertyEditingTests.CustomOverridesRecoverAfterDeclarationRestoration`.

Updating a mounted slot during theme notification restored dispatch deferral, open option refresh and focused popup publication. The focused MonaViewportTests selection at `054902` also exercised a new name while pinned, clearing to the latest revision, reparenting and retained artwork. The test uses a private extension key. The final verification covers registration and drag continuity.

Win64 Debug DurinEditor at `149d5cf331` plus the style family split passed MonaHeadlessTests, including missing brush payloads, no-draw brushes, nested popup artwork and identity deduplication.

At `e0b0605a09` plus the CoreStyle change, the same preset passed MonaHeadlessTests, MonaTextInputTests and SandboxGameplayTests. MonaViewportTests passed the focused `FMonaControls.*Brush*`, `InvalidRolesFallBackAndPublishedArtOutlivesItsStyleSet` and `ImageLeafAndFrameKeepPublishedArtIndependentOfTree` selection. A temporary typed comparison matched all 39 palette defaults, including the window background. MSVC compiled all 14 Mona Styling headers independently with `/Zs` and no forced include or PCH. Local logs have prefixes `20270101-053040`, `20270101-053122`, `20270101-053140` and the header output is under `Build/MonaStyleProbes`. See the workspace evidence and comparison for subsequent checks.

Win64 Debug DurinEditor at `e07c84921c` plus the registry change passed all three `MonaCoreBoundaryTests FMonaStyleSetTests.*` cases covering inheritance, type collisions, fallback, resource visibility, stale publication and reader lifetime. The complete target passed 61 of 62 cases. The unmodified `9989edf2a0` baseline independently failed the same `FMonaRetainedTests.DragTransfersCaptureAndBubblesAcrossTheLiveHitPath` assertion at MonaRetainedTests.cpp line 953. Local log prefixes are `20270101-052156` (baseline), `20270101-052355` (focused) and `20270101-052406` (complete).

The Engine and Sandbox scan at `2e30d2fb75` found 93 direct aggregate includes. The initial header split left 27 styled bases in 22 files for the workspace migration.

### Header migration evidence

Win64 Debug DurinEditor at `2e30d2fb75` plus the header batch and the SplineTests source fix in `d225ba3445`. MSVC 19.44 compiled 16 individual header probes with `/Zs /showIncludes` and no PCH or forced includes. Label and button traces excluded lists, combo boxes, menu anchors and text input. Local output lives under `Build/MonaStage1Probes`. The additional Launch, editor and native consumer build passed. Desktop and GPU targets were compiled only.

MonaHeadlessTests, MonaTextInputTests, ViewportTests, EditorPropertyTests, SandboxGameplayTests, AssetEditorFamilyTests, ContentBrowserWorkflowTests and SplineTests passed. Five failures matched the original tracked sources in the same checkout. See final verification for the remaining failures.

- MonaViewportTests failed `ComplexAndOversizedRunsPreserveCoverageAndRecover`, `DispatchDefersThemeChangesAndDetachedControlsForgetTheirHost` and `HostChangesReachOpenOptionsAndPreserveDraftShaping`. The first run also failed `TextMatchesDirectWriteAcrossScales`, which passed on focused and final runs.
- EditorShellTests failed `PublishesOneRevisionToPopupFocusedEditAndLateSurface`. MaterialEditorInteractionTests failed `CustomOverridesRecoverAfterDeclarationRestoration`.
- Compare local logs under `Build/.agent-state/logs` with prefixes `20270101-051238` (baseline) and `20270101-051630` (final run).

## Goal

Let a module add a named style without editing a central runtime palette or specializing a widget base. Follow UE 5.8 Slate's separation of style data, lookup and control behavior. Preserve [surface and control behavior](../Runtime/Application/MonaWidgets.md#style-selection-and-lifetime) and [editor publication](../Editor/Design/MonaEditorStyle.md#ownership).

Use reviewable commits across Engine, plugins, Sandbox, tests and documentation for the maintainer to consolidate. Delete each old API as its replacement is written. Do not ship or require a parallel registry, legacy palette adapter, forwarding aliases, dual reads, feature flag or deprecation period.

Keep theme YAML, appearance preferences, artwork and visible defaults stable. Split the public controls and style declarations in this migration. The aggregate header forces eight styled bases and the table API into unrelated consumers. Leave list algorithms, declarative syntax, PCH and build scheduling outside this change.

## Target contract

### Slate reference and local choices

Follow the separation between [ISlateStyle](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/SlateCore/ISlateStyle), [FSlateStyleSet](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/SlateCore/FSlateStyleSet) and [SButton](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Slate/SButton). The set owns named data. A widget inherits behavior and consumes a concrete style. Durin keeps its own surface scoping and immutable revisions so editor and game windows can coexist.

For example, `MButton` derives from `MPressable`. Its default name selects a button style. A toolbar can select a different entry of that type without adding a role to Mona, deriving a new button or instantiating another base. An editor feature that needs a new appearance registers data. Introduce a widget subclass only for distinct behavior or composition. Avoid per-family role enums and generated binding classes.

### Ownership and dependencies

| Owner | Responsibility |
| --- | --- |
| MonaCore | Define the generic widget style contract, typed lookup interface, immutable named set, registry and root publication mechanics. Keep concrete control types out of this module. |
| Mona | Own concrete styles, brushes, built-in defaults, CoreStyle, AppStyle and control implementations. Keep [brush data](../../Engine/Source/Runtime/Mona/Public/Styling/MonaBrush.h) and its dependencies here. |
| EditorStyle | Register editor names and construct complete dark and light revisions over the built-in defaults. Own editor-only resources and diagnostics. |
| Hosts and feature modules | Choose the source for each root. Register feature-specific names under a module prefix. Release registrations before unloading their owner. |

Keep dependencies flowing from EditorStyle to Mona to MonaCore. Use MonaCore image references for resource enumeration. Each concrete style validates its own fields and visits its nested resources. Collect unique immutable images, including icon levels and inherited resources. Keep a brush usable as a named resource without an artificial control class.

### Registration and lookup

- Use `FName` for set names, entry names and stable style type identifiers across DLLs. Reject empty names, duplicate local entries under normal name equality, duplicate live set registrations and parent cycles. A child may override a parent entry of the same type. Never mutate a published set.
- Build each revision privately. Retain its immutable parent revision directly. A registry maps names to live publications. Replacing or unregistering a publication affects future discovery only. Existing readers keep their chosen revision. A new parent revision requires publishing a new child to adopt it.
- Keep `GetWidgetStyle<T>` thin. Resolve names, check types before casting and diagnose failures in shared out-of-line code. Search the selected set, its parents and CoreStyle once. A missing child entry is ordinary inheritance. A wrong type is an error. Never reinterpret the entry. Use a valid built-in value of the requested type or its stable type default on failure. Report the key, set and expected type once per failed lookup per revision.
- Invalid entries, including missing required art, produce recorded fallbacks. Intentional no-draw brushes are valid. Reject an editor candidate with validation errors or missing required names before changing the publisher. Validate required names independently of optional lookups.
- AppStyle selects the application default for hosts that opt in. An explicit surface or source wins. An unbound root, null assignment or detached control uses CoreStyle. Never consult a process-wide editor default to fill gaps in a game theme.

### Controls and lifetime

Controls inherit their functional base directly. Give each concrete control typed arguments and setters, for example `SetButtonStyleName`, `SetButtonStyle` and `ClearButtonStyle`. Define its default name in the control. Prefer a direct brush lookup for simple decoration. Put style application and invalidation in the owning implementation file. Do not introduce a replacement templated binding base.

| Action | Result |
| --- | --- |
| Construct without an override | Resolve the control's default name in its current context. |
| Select a name | Remember the new name. Apply it immediately unless a local value is pinned. |
| Supply a valid explicit value | Own a copy even when equal to the inherited value. Never retain a pointer to caller storage. |
| Clear the override | Resolve the last selected name against the current surface. |
| Refresh or reparent | Rebind inherited data, preserve explicit overrides and independently refresh frame and child state. |

Borrowed pointers must be backed by the owning revision. Keep the old revision alive until all affected controls and popups have rebound or dropped borrowed data. Apply the same rule to detach and teardown. Draw submissions retain their own resources. Cache resolved data between changes so paint does not repeatedly traverse the registry.

### Public header boundaries

Delete `Widgets/MControls.h` with its consumers. Give independent controls focused headers under Mona. Keep related private implementation details together. Do not install an umbrella or use a PCH to restore transitive dependencies.

| Public entry | Required boundary |
| --- | --- |
| Text and labels | Include the text base and relevant style data. Keep text input, tables, menu anchors and numeric editing out of a label consumer. |
| Input and layout | Separate border and pressable behavior from button, check box, combo and numeric controls. Only editing controls need the text input method interface. |
| Rows and views | Move the concrete row to its own Mona header. Keep table behavior in MonaCore. A button or label must compile without `MListView.h`. |
| Styling | Separate concrete style values by family from named set construction. Include complete types for by-value storage. Keep defaults, registry traversal and resource discovery out of widget declarations. |
| Editor toolbar | Keep command and composition behavior in EditorStyle. Move decoration construction into the implementation and replace style-only subclasses with configured images or borders where behavior is identical. |

### Delete first

After recording the baseline and mapping consumers, remove obsolete assertions and declarations before migrating call sites. Use compiler errors to find remaining dependencies. Keep the tree private until the single acceptance gate passes.

| Remove immediately | What still needs coverage |
| --- | --- |
| `TMonaStyled`, the `FMonaStyles` aggregate, member-pointer arguments, palette factories and role setters | Resolve the typed name once on binding or change. Exercise one feature-owned style through a real control without modifying runtime defaults. |
| Exact `FallbackRoles` vector order, direct `Set->Values` comparisons and the fixed seven-resource count in `InvalidRolesFallBackAndPublishedArtOutlivesItsStyleSet` | Move invalid-entry and shared-image checks to the set owner. Verify the requested fallback and deduplication by resource identity. Keep the draw submission alive across replacement and check final image release in the surface case. |
| Whole-palette cloning and snapshot pointer equality as the sole evidence of coalescing in `HostRolesCoalesceAndLocalOverridesSurviveReparenting` | Check final paint and measurement work, independent roots, explicit overrides, clearing and reparenting. Retain a snapshot identity check only where identity itself is the behavior under test. |
| Fixtures and duplicate cases whose only purpose is exercising retired overloads or a fixed role list | Retain dispatch deferral, open popup refresh, editing continuity, rejected publication and resource lifetime. Keep each failure at the lowest layer that can observe it. |

Delete a whole test only when no independent behavior remains. Do not introduce compatibility tests, source-text bans or permanent timing assertions.

## Implementation Stages

### Stage 0: Define the migration contract

- [x] Separate the current palette API from lasting surface behavior and clarify editor publication ownership.
- [x] Select the named style model, failure semantics, lifetime rules and workspace migration boundary.
- [x] Identify obsolete assertions and select control header boundaries from the compiler traces.

### Stage 1: Replace the style system across the workspace

Depends on Stage 0. Complete the following work in order in one working tree. These are internal tasks with a single acceptance gate.

- [x] Refresh the consumer scan across all projects in [Durin.dworkspace](../../Durin.dworkspace), including plugin sources and tests. Confirm the original Build Insights captures are available.
- [x] Remove the aggregate include and migrate direct dependencies across both projects. Check each control header without a forced PCH and inspect the label and button include trees.
- [x] Drop the fixed resource count and ordered fallback vector in the surface test. Check shared image identity once and keep the submitted artwork release check.
- [x] Map every palette field to its CoreStyle name, type, owner and default. WindowBackground becomes Window.Background. The other keys retain their field names. Popup options stay inside Menu and Combo.
- [x] Publish built-in defaults for desktop and headless users, register the revision and retire it on module teardown.
- [x] Finish the deletion table with the named set migration. Move fallback checks to the set owner and replace snapshot-only checks with observed paint and measurement behavior.
- [x] Build immutable named revisions in MonaCore with typed lookup, validation and visible resource enumeration.
- [x] Register named revisions with safe replacement and removal in MonaCore.
- [x] Verify a feature-owned named style through registration, control selection and retirement.
- [x] Replace the fixed palette and template base. Register editor revisions. Wire root publication, teardown and resource enumeration. Migrate direct reads in layout and paint, including window submissions, dock decorations, menu option frames, table scrollbars, tree guides and highlighted text.
- [x] Split style value headers by family, give each concrete style a stable type name and enumerate its nested resources.
- [x] Repeat the standalone probes after replacing the styled bases.
- [x] Migrate control declarations, constructors, style application and overloads together. Cover text, input, rows, splitters, menus, docking, editor decorations and feature-private controls. Preserve custom content and interaction state.
- [x] Migrate all runtime, editor, Launch, plugin and Sandbox callers, theme builders and test fixtures. Update the runtime and editor contracts with the implemented APIs and replace the current palette example. Repair incoming links before removing its heading, including the link in this plan.
- [x] Verify that `TMonaStyled`, `FMonaStyles`, member-pointer roles, `SetStyleRole` and fixed palette reads are gone from live consumers. Review the diff for duplicated lookup, registration and lifetime logic.
- [x] Satisfy final acceptance and record the tested revision, configuration, selections, measurements and remaining limitations here before closing the plan.

## Final acceptance

Use the [build workflow](../Agents/BuildAndRun.md) and [test workflow](../Agents/Testing.md). Run a Win64 Debug DurinEditor `all` build for the public widget layout and cross-DLL changes. Verify the DurinGame consumers including Sandbox under the game preset to catch editor dependencies. Select native tests separately through the registry. Combine compatible targets and reuse valid results.

| Risk | Required evidence |
| --- | --- |
| Lookup and ownership | Cover extension registration, same-type child override, duplicate and cycle rejection, wrong type, missing names, invalid art, parent replacement and unregister with live readers. |
| Refresh and editing | Migrate [control tests](../../Engine/Tests/Native/EngineTests/Private/Viewport/ViewportDisplaySourceTests.cpp). Check deferred changes, reparenting, equal-value pins, name changes while pinned, clearing, caret, undo, focus and drag continuity. Verify paint-only changes avoid remeasurement. |
| Editor and resources | Exercise [editor publication](../../Engine/Tests/Native/EngineTests/Private/EditorStyleTests.cpp), [artwork retirement](../../Engine/Tests/Native/EngineTests/Private/Viewport/MonaSurfaceTests.cpp) and [property editing](../../Engine/Tests/Native/EngineTests/Private/Viewport/DetailsSelectionTests.cpp). Verify rejected revisions, live popups, late windows, independent roots and no spurious transactions. |
| Compilation | Repeat the comparison below. Require zero `TMonaStyled` events and investigate any repeatable front-end regression or equivalent new template hotspot before acceptance. |

### Build Insights comparison

The second capture attributed 724 ms to `MControls.h` excluding nested includes. Of that work, 418 ms came from `TMonaStyled` in this header. The same template contributed 165 ms in `EditorToolbar.h`. Compare the migrated controls as a group and inspect the new toolbar dependencies. A deleted filename alone provides no evidence of lower cost.

Reference capture at `ce501721d0` used MSVC 19.44, Win64 Debug DurinEditor, the shared PCH and one build job. In the second run the three CL invocations totaled 13,144 ms, including 11,653 ms of front-end time. The 42 outermost `TMonaStyled` events totaled 731 ms within that work. These overlapping measurements do not predict wall-clock savings.

Use the same preset and toolchain. Recompile only the editor objects for `RetainedBrowser.cpp`, `MonaDetails.cpp` and `SceneViewportPanel.cpp` through ContentBrowser and LevelEditor. Check the build log for extra compilations. Collect two serial Build Insights level 3 traces with template analysis per version, verify zero lost events and compare warmed runs. Record per-file CL and front-end times, header costs excluding nested includes and outermost template families. Keep raw traces under ignored `Build/`. The original local captures are `Build/MonaInsights-30708` and `Build/MonaInsights-26480`. Recapture the baseline before editing if unavailable or inputs have changed.

### Migration measurements

The same toolchain, PCH, preset and one-job build at `8adc298d7a` plus the migration produced `Build/MonaInsights-Stage1-31232` and `Build/MonaInsights-Stage1-4088`. Both logs showed only the requested three compilations. Both ETLs lost zero events and had zero `TMonaStyled` instantiations. Times in milliseconds are independently rounded.

| Translation unit | Baseline CL / front end | First CL / front end | Warm CL / front end |
| --- | --- | --- | --- |
| RetainedBrowser.cpp | 4658 / 4002 | 4735 / 4035 | 4412 / 3753 |
| MonaDetails.cpp | 4682 / 4245 | 4538 / 4082 | 4716 / 4057 |
| SceneViewportPanel.cpp | 3804 / 3406 | 3539 / 3135 | 3688 / 3285 |

Warm CL time fell to 12,817 ms and front-end time to 11,095 ms across these files. MonaDetails took 34 ms longer overall in the second run despite a faster front end in both captures. The 16 control headers together cost 173 and 160 ms excluding nested headers. EditorToolbar cost 80 and 85 ms. Warm header leaders were MListView (260 ms), MWidget (241 ms) and MonaDrawElements (228 ms). Outermost template families were led by `std::span` (474 and 470 ms, previously 370), `random_access_range` (158 ms both times) and `TTypedTableView` (57 ms both times). In MonaDetails the warm span cost rose from 189 to 230 ms. Its largest individual events included property pointers in ITransaction and resource pointers in RHICommandList (16 ms each), followed by component option pointers (12 ms). No single new style template accounts for this increase. These samples measure three translation units only.
