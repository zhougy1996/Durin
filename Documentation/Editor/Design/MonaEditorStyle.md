# Mona Editor Style

Summary: Define light and dark themes and publication lifetime for retained editor windows.

Modules: EditorStyle, MainFrame, LevelEditor, ContentBrowser, Mona, MonaCore

## Ownership

[MainFrame](../../../Engine/Source/Editor/MainFrame/Private/EditorHostWindows.cpp) selects the theme during initialization. The primary and floating Level windows opt into the application style source. The shared editor publisher registers `EditorStyle` as a child of [CoreStyle](../../Runtime/Application/MonaWidgets.md#corestyle-defaults). Independent preview publishers keep their revisions private.

[EditorStyle](../../../Engine/Source/Editor/EditorStyle/Private/EditorStyle.cpp) owns editor appearance and builds a candidate on the UI thread. Publish a complete, validated theme only at a UI boundary. An invalid metric or any role that required error recovery rejects the whole candidate. Keep the previous theme and revision on rejection. Equal themes retain the same revision.

Bound windows, their live popups and windows opened later in the same session follow the same publisher. Each root adopts its revision under the [surface publication rules](../../Runtime/Application/MonaWidgets.md#surface-publication). Preserve [local overrides and interaction state](../../Runtime/Application/MonaWidgets.md#style-selection-and-lifetime) during a switch. Independent preview and game roots keep their own theme choices.

Shutdown unregisters the current editor revision and releases the application and publisher references. An existing surface can finish with its last revision without joining a subsequent host session. A new session must not redirect an existing window to its publisher.

## Theme configuration

[Dark](../../../Engine/Configs/DurinEditorTheme.Dark.yaml) and
[Light](../../../Engine/Configs/DurinEditorTheme.Light.yaml) define two maps.
Use quoted linear `RRGGBB` or `RRGGBBAA` values. The optional leading `#`
does not change the encoding. Missing or malformed colors keep their built-in
defaults. Reapply appearance preferences or restart after editing a file.

- `Widgets` supplies packed Mona tints for panels, controls and text.
  `SecondaryText` gives Debug messages an intermediate emphasis between
  `Foreground` and `Muted` using the Compact typeface.
- `Visuals` supplies float RGBA for grids, selection, gizmos and component
  visualizers. Use `FEditorStyle::Get().GetVisuals()` at
  draw time. Use `Pixels` for measurements in base pixels that follow UI scale.
  Mona widget dimensions already include their preference scale.

When migrating a customized theme, move matching scene colors from
`SemanticColors` to `Visuals`.

## Roles

[FEditorTheme](../../../Engine/Source/Editor/EditorStyle/Public/EditorStyle.h) stores packed linear AABBGGRR tints and logical dimensions. Panel supplies the opaque window clear and tree background. Raised marks controls, Input marks editable areas and Popup separates options from the underlying panel. Selection fills an active row. Its selector and keyboard focus use Focus. Preserve a visible mark when foreground colors are similar.

The Widgets palette defines Success, Info, Warning and Error independently of
the Visuals palette. Each supplies a matching mark brush. Alert text uses
Warning. ErrorText, invalid docking outlines and field validation use Error.

The content browser paints folder and document artwork directly over the
TableRow background so hover and selection remain visible around the silhouette.
Pending previews use InfoMark and failed previews use ErrorMark. Cards inherit Label and
Caption typography. Regular cards center each fitted line beneath the preview
with one unit of label padding. All items share a square preview and the same name
baseline. Leave six units between the preview and the name slot. Folder and
document artwork fills 90% of the longer axis. Folder
and redundant type captions stay empty without changing row height. Compact cards
keep left-aligned text beside the preview. Selected cards use Status for the
type line to increase contrast while retaining Caption metrics.

The retained directory tree puts the project root first and uses heading
text for all roots. Engine and extension roots use SharedFolder. Other rows
use Folder. The two roles share closed and open artwork. Rows are 26 units
high, with 14 units per level and a six-unit gap between icon and name.
TreeGuide colors the indentation lines and thin divider. The divider keeps
the standard splitter hit area. TreeSelection preserves the current directory
when focus moves to search or results. Hover uses Raised.

The editor supplies the icon identity. Mona retains the same logical image
extent when only the tint changes.

Content browser list rows pair the name with a catalog icon and align
binary sizes at the trailing edge. Header labels use the same horizontal
alignment as their cells. The active direction follows the label. Idle
column dividers use the normal splitter brush and expand on hover or drag.

Buttons and fields share CornerRadius. FocusWidth controls the inset ring. Editable fields have a one-unit separator outline. Popup options meet at square edges. A shared 17 × 17 alpha mask stretches across the popup with eight-unit margins. The mask is built during theme construction and retained by the style set and any outstanding snapshots.

ControlHeight (26) and RowHeight (24) include the body line and symmetric padding for controls and popup rows respectively. Spacing applies to standalone labels. Use [typed role inheritance](../../Runtime/Application/MonaWidgets.md) for changing presentation. A local override pins the entire selected role until cleared.

## Typography

All distances are logical units measured from the top of the line. The editor requests installed Windows faces through DirectWrite. Segoe UI, Segoe UI Semibold, Consolas and Microsoft YaHei were available on the validation machine. DirectWrite handles mixed Chinese and Latin runs. No font files are redistributed.

| Role | Family | Weight | Em | Line | Baseline |
| --- | --- | ---: | ---: | ---: | ---: |
| Body | Segoe UI | 400 | 14 | 20 | 15 |
| Heading | Segoe UI | 600 | 15 | 21 | 16 |
| Caption | Segoe UI | 400 | 12 | 18 | 14 |
| Compact | Segoe UI | 400 | 13 | 18 | 14 |
| Numeric | Consolas | 400 | 14 | 20 | 15 |
| Shortcut | Segoe UI | 400 | 13 | 18 | 14 |

For visual comparisons, record the published theme source, embedded artwork revision, installed face files and display scale together. Compare the same actor selection, viewport and visible row count. Record density changes with matching screenshots. Review the keyboard focus mark, selection, disabled state and overlay input boundaries on the live host.

## Control states

Editor buttons center their captions. Fields and popup options align their text six units from the left. Vertical padding follows the line height. A control keeps the same hit rectangle across state changes. Runtime controls retain their own default alignment and uniform padding.

| Surface | Accepted feedback |
| --- | --- |
| Button | Raised at rest, lighter on hover, darker blue while pressed inside. Leaving the hit area removes the pressed fill. Disabled captions use Disabled on Panel. |
| Keyboard focus | Inset focus ring. Enter or Space activates a pressable once per fresh key press. |
| Checkbox | Hollow square, tick or dash in one 16-unit slot. Mixed requests unchecked, matching UE 5.8 SCheckBox. The owner may reject the request. |
| Combo | Disclosure changes direction. A left mark indicates the selected option and the fill follows navigation. Escape dismisses the popup. |
| Text and numeric | Dark inset field, hover outline, read-only leading mark, selected text fill and visible caret. Invalid edits replace the ring with a warning underline. Numeric range uses a bottom strip. |
| Table | Active and inactive selections have distinct fills. A leading stripe marks selector focus. Drop above and below use insertion lines. Drop onto outlines the row. |
| Splitter and scrollbar | Neutral handle, brighter hover and accent during capture. Keep the separate nine-unit splitter hit width and twelve-unit scrollbar track. |

Run `EditorGridVulkanTests FEditorGridVulkanTests.MonaEditorControlStatesAtFixedDensity` through DevTool test. Rows show button, checkbox, edit and selection states. The last two cells show drop below and drop onto. The 200% matrix uses 152 × 26 logical cells. The simulator uses the same input dispatch and paint path as the editor.

Combo and tree disclosure are indicators within their named controls. Standalone command icons need a reachable command label and any bound shortcut in the workspace menu.

## Level panels

Outliner rows reserve a 26-unit visibility gutter even on folders and the level root. The depth-aware expander precedes the centered 16-unit class icon and body label. At 360 units of inner width the muted type column takes 148 units at the right edge. Narrower rows return that space to the name. Both labels use end ellipsis. A hidden Actor retains a selectable row and shows a crossed eye and dimmed text. See [visibility commands](../Architecture/LevelEditing/ViewportEditing.md#outliner-visibility).

Outliner, Details, Content Browser and Console share Mona’s `MSearchBox`. Each host supplies the icon brushes and consumes the draft via `Refresh()`. The search strip has a magnifier, a muted hint and a clear affordance only when the query has text. Clearing restores input focus. Details places Favorites, Modified and Advanced beside property search.
Active icons use the checked tool style. Narrow panels move these switches
into View Options and mark the menu when a filter is active. The Actor
title shows its input frame only during rename. Component search, Lock
and Add use toolbar icons and share an actions menu on narrow panels.
Outliner shortens Options
to an ellipsis. Its footer switches to compact counts and a visibility icon,
then leaves the count and moves the visibility action into Options. The clear button adds no Tab stop.

Content Browser uses `MResponsiveToolbar` to keep navigation and actions on opposite ends. Search takes up to 320 logical units on a single row. When the middle group wraps, search fills the second row beside `MFilterButton`. The filter uses the checked tool style for active types and keeps the type in its tooltip when the caption is hidden.

Details category headers keep three units of space above a transparent row.
A one-unit rule at half opacity separates the title from its fields. The whole
row toggles the group. Hover brightens only the disclosure arrow and text.
Keyboard focus adds a leading mark. Filtered categories stay open without a
disclosure arrow. In two-column layouts, property names reserve the disclosure
arrow space and align with the category title. Each nested group adds 16 logical
units to its children’s names. The value column and reset slot stay fixed.
Stacked property names and standalone messages keep a nine-unit left inset.
Two-column editors have two units on each side. When the label moves above
the value, the field and its reset slot share a nine-unit inset on both sides.
Array rows and whole-row controls use the same inset. Editors keep one unit
above and two below including the quarter-opacity grid line.
[Details row margins](../../../Engine/Source/Editor/DurinEd/Public/PropertyEditor/DetailRowLayout.h)
apply once around custom content, including material pickers and separators.
Rows with their own property columns provide
these insets only once. The column divider uses 35 percent opacity at rest and full feedback during hover and drag. Hover spans the label and value. Use the workspace toolbar or keyboard shortcuts for Undo and Redo.

Scalar and read-only text rows share a draggable divider. The initial split is equal, with at least 96 units for the name and 156 for the value. Resettable fields keep a 26-unit slot even when the arrow is hidden. Labels omit a repeated category prefix and keep the full name in search and help. Below 280 logical units the label moves above the value. Vector and rotation axes stay visible while their parent group is open,
unless a property explicitly requests a collapsed default. Each vector or
rotation has one 26-unit reset slot after the last field. Inline titles follow the shared column split, reserving at least 100 logical units for the title and 88 per axis. When the title moves above the axes, include the extra outer insets before deciding whether all axes fit. Vector and rotation rows with the same axis count switch layouts together regardless of signs, units or draft length. Numeric fields use one spacing unit of horizontal padding and display degrees as °. Keep the title on the same line when the title, axes and reset slot fit. Otherwise move the title above the fields, then stack the fields in traversal order if needed. Red, green and blue supplement X, Y and Z. Mixed axis values display Mixed. Reflow waits for pointer capture to end. Array and map headers show the count. Resizable collections provide Add.
Dynamic arrays keep Add in place when the Clear All menu is hidden. Scalar
array elements share a line with their index and any available actions.
Fixed arrays preserve named slots. Maps group each key and value with an
entry menu for removal. The reset arrow has a 26-unit target. See [Details ownership and history](../Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot).

The [Level viewport](../Architecture/Framework/WorkspaceFramework.md#level-surface-and-panel-lifetime) shares [editor strip and tool widgets](../../../Engine/Source/Editor/EditorStyle/Public/EditorToolbar.h) with MainFrame. Move, Rotate and Scale identify the active mode. Frame sits across a divider. Below 580 logical units the buttons retain their names and show only artwork. The viewport overflow menu lists clipped commands and the frame rate when needed. The status yields space to a fixed 76-unit [FPS readout](../Architecture/LevelEditing/ViewportRenderingDiagnostics.md#statistics-and-inspection) at the right edge. The camera preview uses a 24-unit title and a lower-right margin of 12. It retains the camera aspect ratio and hides if the image and title cannot fit. A two-unit outline uses Running during play and Warning during pause.

## Workspace and docking

The primary window keeps five rows in order. The menu and document well share the Input background. The document well aligns with the left edge of the editor toolbar. The toolbar uses square corners so the active tab joins its Panel background without a notch. A five-unit gap separates that toolbar from the docked panels. The panel frame owns the outer corners. Viewport, Outliner and Details place
their first toolbar directly on the Panel surface with six units of horizontal
padding and three units of vertical padding. The one-unit rule below the tab
well is inset six units at each end and uses half the brush opacity.
The Viewport tool divider matches the muted status bar divider. Floating areas use panel tab wells and omit the primary menu, document row and Level toolbar. Play uses the Success icon tint. Checked tools use a subdued fill and a selection outline. A separator divides save and history from play controls. Level menu groups yield their trailing slots to a keyboard-accessible overflow menu when the measured contents no longer fit. A checked action can change caption and artwork while retaining its command identity. Checked menu entries have a separate mark column. The shortcut column follows the active binding. The compact icon row keeps command names on its controls and exposes the labeled actions in the menus. An action without artwork keeps its text even in compact mode.

Use Status for high-contrast caption-sized feedback, Alert for warnings and errors and OverlayText for preview information. Errors include a text prefix. Use Heading for section labels. Texture source actions share a menu beside Save. Keep the build action visible. Use passive overlay captions for mesh statistics and texture dimensions. Apply the same roles to both asset toolkits so a theme publication reaches open windows.

A short leading mark identifies the foreground panel in each stack. It uses the caption color at 65% opacity until focus enters the stack, then changes to Focus. Keyboard focus on a tab or close control adds its own ring. Optional tabs reserve their close target at all times. The glyph appears on the foreground tab, a hovered tab or a focused close target.

[Document tabs](../../../Engine/Source/Editor/DurinEd/Private/Widgets/DocumentTabWell.cpp) reuse the dock tab button and close control. The current document keeps its inset top accent when focus moves to Details. A separate asterisk and read-only label precede the ellipsized title. The Documents menu exposes the path for same-name documents and copies the current path without truncation. Use Tab to reach the menu, Enter to open it, the arrow keys to select an entry and Escape to dismiss it.

A three-unit insertion line identifies the target tab edge. A translucent area with a focus outline shows the intended stack or split. A warning outline indicates an invalid target such as the source tab itself. The preview disappears on cancellation. Drop recomputes the proposal and the workspace rechecks the target before publication.

## Console

The toolbar caps search at 420 logical units. Warning and error counts use
the corresponding mark tints. The follow toggle and clear action share
[MIconButton](../../../Engine/Source/Runtime/Mona/Public/Widgets/MIconButton.h)
with editor tools. The host supplies icon brushes, captions and checked state.

Log levels, metadata, messages and command output share Compact metrics.
At 100% scale the level column occupies 56 logical units. The first line
uses 18 units plus three units of padding above and below. Each additional
wrapped line adds 18 units. Level labels use weight 600. Fatal uses weight
900 for its label and 700 for the message.

## Status bar

The footer uses the menu surface without a top rule. The primary workspace
meets the footer directly so its controls sit midway between the panels and
the window edge. Floating workspaces retain a five-unit bottom margin.
Content Browser, Console
and Activity Log sit on the left with muted Caption text, matching 16-unit
catalog icons and a five-unit gap. The command frame supplies hover, focus,
pressed and checked states. A short accent marks the active drawer.
The primary bar aligns messages and task actions to the right. A document
bar separates its status from the commands with a vertical divider at half
the theme separator opacity. Ready uses muted Caption text and SuccessMark.
Task and notification messages use Status text.
Progress and informational messages share InfoMark. Success, warning and error
notifications use SuccessMark, WarningMark and ErrorMark respectively.
Keep progress, warning and error information in the message
so the indicator is supplementary. See [host presentation](../Architecture/Framework/WorkspaceFramework.md#editor-host-presentation)
for command routing and compact behavior.

## Class icons

[FindClassIcon](../../../Engine/Source/Editor/EditorStyle/Public/ClassIconFinder.h) walks the reflected class hierarchy from the requested class to its parents. The nearest registered glyph wins. An unknown class leaves the fallback to the caller. The lookup returns an icon identifier so the existing catalog still owns pixels, tint and DPI selection.

A feature module owns an `FClassIconSet` on the editor thread. Publish the complete set of live classes during startup. A duplicate class within the set or across publishers rejects the entire publication. Core tracks the set as a modular feature. Reset the set before unloading its classes. Reset and destruction withdraw the publication before freeing its mappings, including during process exit.

[LevelEditor](../../../Engine/Source/Editor/LevelEditor/Private/Panels/LevelEditorPresentation.cpp) owns the concrete component and actor mappings and the component picker categories. Details uses the grid glyph for unmatched components. The Outliner checks class icons first, then uses the mesh glyph for actors with a static mesh component and the actor glyph otherwise. Keep concrete rendering component headers out of panel code when only a glyph or category is needed.

## Icon authoring

[EditorIcon](../../../Engine/Source/Editor/EditorStyle/Public/EditorIcons.h) shares one immutable resource per catalog entry. The SVGs have a 16-unit extent. The editor embeds white RGBA variants at 16, 20, 24 and 32 pixels. Paint supplies tint. The first eight SHA-256 bytes of the versioned SVG source identify each revision in the generated index and payload.

Use these glyphs at their logical size. DPI selects the raster level independently of the destination rectangle. Larger illustrations such as the [Content Browser folder tile](../../../Engine/Source/Editor/ContentBrowser/Private/Panels/RetainedBrowserGrid.cpp) draw shapes directly at the target extent. Tree and list folders use the small catalog glyph.

For artwork changes only, install resvg-py 0.6.0 (MIT, resvg 0.51.0) and Pillow 11.3.0 (MIT-CMU) in an isolated Python environment. Run `python Engine/Source/Editor/EditorStyle/Art/Generate.py` and commit the SVGs, `Public/EditorIcons.inl` and `Private/Icons.rgba` together. Repeat with `--check` to verify byte equality. Normal builds embed the checked-in bytes without Python. The game has no dependency on this catalog.
