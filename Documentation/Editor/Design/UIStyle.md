# Editor UI Style

Summary: Define editor visual tokens, spacing, typography, colors, icons, and interaction styling.

Modules: MonaImGui, DurinEd

The immediate controls in this document remain in native tests. The retained workspace uses
[Mona Editor Style](MonaEditorStyle.md).

The editor uses three layers of styling and persistence:

- `MonaImGui` owns shared design metrics, immediate UI scaling, semantic colors, and reusable controls.
- `Engine/Configs/MonaImGui.*.yaml` owns ImGui and semantic theme colors only.
- `LevelEditorWorkspace.yaml` and `imgui.ini` own user preferences and user-adjusted layout state.

## Choosing Where A Value Lives

Use `ImGuiStyle` for standard padding, spacing, borders, and rounding. Use
`MonaImGui::GetUIStyleMetrics()` for shared editor measurements and
`MonaImGui::ScaleUI()` for component-specific measurements expressed in base design units.

Keep a value local and give it a descriptive name when it defines one component's geometry,
such as a viewport icon path or content tile layout. Do not share unrelated values merely
because they currently have the same number.

Persist values only when users can change them. Product defaults and validation limits stay
in type-safe C++ policy constants; colors that must vary between light and dark themes use
`EUIThemeColor` and the YAML `SemanticColors` map.

In the dark theme, generic chrome interaction uses a neutral graphite scale:
hovered controls become lighter without changing hue, and pressed or active
controls advance one more brightness step. Check marks, slider grabs, keyboard
navigation, text selection, and docking targets use the same neutral family;
docking feedback relies on contrast and transparency instead of an accent hue.
Use amber for warnings and blue for information and asset identity.
[EditorStyle](MonaEditorStyle.md#theme-configuration) owns scene selection and axes.

Use `MonaImGui::BeginContentTabBar()` and `EndContentTabBar()` for tab bars that
switch views within one editor panel. The shared control presents adjacent tabs
as one contiguous group, enables the selected overline, and takes its selected,
hovered, dimmed, and overline colors from the active theme. Panels must not remap
tab colors or spacing to header, check-mark, or local literal values. Docked-window
tabs remain owned by ImGui docking but consume the same global tab tokens.

Zeros, normalized ratios used by algorithms, collection counts, and mathematical tolerances
are not UI design tokens.

## Dynamic Font Sizes

ImGui 1.92 bakes a separate font entry for each font and requested pixel size. Any editor
control that derives an explicit font size from a continuous value, such as a slider, zoom,
animation, or resizable tile, must pass that size through
`MonaImGui::QuantizeDynamicFontSize()` before calling size-aware APIs such as
`ImFont::CalcTextSizeA()`, `ImDrawList::AddText()`, or `ImFont::GetFontBaked()`.

The helper rounds to a shared 4-pixel grid. Use the same quantized value for measurement,
layout, and drawing. Fixed semantic font sizes and calls that use the current ImGui font size
do not need quantization. Do not introduce a component-local rounding step; keeping one grid
across the editor bounds font-atlas growth and maximizes reuse of baked glyphs.

`ImGui::PushFont()` is different: its size argument is a base size before global scaling.
Choose it from a bounded, discrete set of semantic sizes; do not pass a continuously changing
value or a value returned by `QuantizeDynamicFontSize()` directly.

## Responsive Layout

Level Editor toolbars classify their available width as full, compact, or narrow with
`ResolveEditorUILayout`. Full layouts expose all controls, compact layouts prioritize search
and primary actions, and narrow layouts move secondary actions to another row or an overflow
menu. New panels should degrade in the same order instead of clipping fixed-width controls.

## Bottom Drawers

The [workspace shell](../../../Engine/Source/Editor/MainFrame/Private/Workspace/WorkspaceShell.cpp)
shares one overlay slot between Content Browser and Console. Its height is
55% of the primary window height, capped at 440 logical units. Switching
drawers preserves the original focus target. The focused control receives
Escape first. [MWidgetDrawer](../../../Engine/Source/Editor/DurinEd/Public/Widgets/MWidgetDrawer.h)
requests dismissal for an unhandled Escape press and ignores key repeats.

**Dock in Layout** puts Content Browser below Level. **Window > Console**
moves the Console to its own window. The [workspace commands](../Architecture/Framework/WorkspaceFramework.md)
focus an existing surface and preserve its state.

## Editor Main Window Title Bar

The editor primary uses a system caption. MainFrame mounts the retained
[workspace menus](../Architecture/Framework/WorkspaceFramework.md) in the client area.

## Validation

Check editor UI changes in both color themes at 75%, 100%, 125%, 150%, and 200% UI scale.
Resize the Content Browser and Scene Viewport through all responsive modes and verify that
controls remain readable, clickable, and non-overlapping. Editor UI changes require a
`DurinEditor` build and runtime smoke test.
