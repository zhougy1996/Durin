# Viewport Rendering Diagnostics

Summary: Define Level Editor render controls, the viewport statistics summary, and sampled Render Graph inspection.

Modules: LevelEditor, Engine, RenderCore, Renderer

Last reviewed: 2026-12-30

## Ownership

The Level Editor presents per-viewport policy and immutable completed results.
Statistics publication, viewport isolation, capture revisions, and failure
availability belong to [Viewport Rendering](../../../Runtime/Rendering/Pipeline/ViewportRendering.md#viewport-rendering-statistics).
Graph capture contents belong to [Render Graph diagnostics](../../../Runtime/Rendering/Pipeline/RenderGraphDiagnostics.md#render-graph-diagnostics).
The UI never changes rendering from telemetry or waits for GPU completion.

## Buffer Visualization

Open **Buffer Visualization** in the Level viewport display popup. The checked
entry and viewport label identify the current target. **Return to Scene**
restores the original shading and raster choices. Choosing Lit or Unlit
directly also exits inspection. Wireframe retains the selection. A channel
that requires unavailable GBuffer attachments shows magenta and the label
explains which mode to use. Pending material preparation keeps the scene
visible.

Choose **Overview** for a four-by-four grid. Hover a populated tile to
highlight it and see any availability warning. Double-click to inspect that
target alone. Choose **Overview** again to return to the same layout. Blank
slots show the underlying scene and ignore double-clicks. Labels and the
yellow outline are viewport overlays.

**Ctrl+click** a pixel in a single view or Overview to inspect its full-resolution
source. The readout shows the target, zero-based coordinates within the fitted
view, values, display range and frame. Custom channels show raw RGBA
unless the sampled material specifies units. Tile borders, label strips and
empty slots do not select pixels. SceneDepth uses SceneDepthWorldUnits for
the readout so the preview clamp does not hide distant surfaces. Normal
readouts convert encoded RGB to signed world-space XYZ.

Adjust **Display range** in the Buffer Visualization menu to map a chosen
interval of material output to 0 through 1 before display. **Reset range**
restores 0 through 1 for this viewport. **Export display PNG** writes the
display conversion without the viewport overlays. **Export linear float PFM**
writes unscaled RGB float32 material output. Overview exports each occupied
slot at full view resolution in slot order. Look under the launch Saved
directory in `BufferVisualization`. The viewport reports completion or an
error. Use **Cancel capture** or Escape to stop a pending request. A resize,
selection change or closed viewport also cancels it. Completed files remain.

Use Lit and Solid to inspect occlusion. **Ambient Occlusion** shows the
scene's resolved visibility, or white when GTAO is disabled. **Material AO**
shows the authored material value. Neither option enables GTAO.

`FLevelEditorViewportClient` owns the selection in its view settings. The
menu enumerates the [Engine catalog](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials)
and routes changes through `ChangeBufferVisualizationMode`. Selection does
not propagate to asset previews or the settings copied into a PIE window.
Grid, gizmos and other renderer assistance stay out of the selected output.

## Render Controls

The leftmost Mona toolbar button displays the current shading or buffer
and, when space permits, rasterization. It opens a scrollable
[Render Options panel](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/MViewportRenderOptions.cpp)
over the image through the application menu stack. Changes apply immediately.
Each combo opens a nested list. Choosing a value keeps the settings panel
open. Escape closes the innermost level. Closing the panel returns focus
to the scene. Expanding Buffer Visualization loads the material catalog
on demand. See the [viewport guide](../../Guides/BufferVisualization.md).

During editing, **Editor Camera** exposes position, fly speed and presets,
clip planes, fade start and render distance. Camera fields apply on commit.
**Restore View Defaults** resets clip and distance settings. **Transform**
selects World, Local or Parent space and toggles snapping. Scale always uses
Local space.

The panel applies the [choices and permissions](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportRenderOptions.h).
Mona resolves the live settings client again before dispatch. Embedded play
uses the main viewport. Detached play targets the play window. A target or
permission change dismisses the previous panel. Buffer selection and GPU
instance culling require an editable editor scene. Collision can be toggled
during play. World Partition overlays require the corresponding partition.
The Level viewport client owns capture and pixel inspection. The Mona overlay
uses the renderer's tile boundaries and leaves pointer input with the scene.

Select a directional light and use `Shadows` in Details to author its cascade
count, shadow distance, bias and contact shadow length. A length of zero
disables contact shadows. Under `Advanced Shadows`, `Cascade Distribution
Exponent` controls the ratio between successive perspective cascade lengths.
`Cascade Transition Fraction` controls how much of each interval blends into
the next. Set it to zero for hard switches. These properties are saved with
the light. Use `Cascade Index` and `Cascade Transition` in the shadow debug
menu to inspect coverage and blending.

The viewport's `Directional Shadows` group controls view quality. `Enabled`
gates all directional shadows. `Max Cascades` limits each light to 1–3
cascades. `Distance Scale` multiplies each authored distance and resets to 1.
`Resolution` selects the requested square size per cascade (256, 512, 1024,
2048 or 4096). `Filter Quality` selects the PCF tier. `Allow Contact Shadows`
permits tracing on eligible lights. See [directional shadows](../../../Runtime/Rendering/Features/DirectionalShadows.md)
for effective limits.

Under `Debug Views`, `Contact Visibility Route` selects Auto, Compute Only or
Fragment Only. Auto prefers compute with fragment fallback. `Shadow > Contact
Shadow Contribution` shows the main light's contact contribution when available.
It is mutually exclusive with shadow map diagnostics and leaves the light
and quality settings unchanged. `Reset Debug Views` clears diagnostics and
restores the automatic route.

Under `Post Processing`, use `GTAO` and `GTAO Quality` for ambient
occlusion. Bloom resolution is available while Bloom is enabled. FXAA
has its own toggle. Cloud quality and cloud diagnostics are independent.

## Statistics and Inspection

The Mona Level viewport shows FPS at the right end of the toolbar during editing, play and pause. When space runs out, the **…** menu exposes the FPS button and any clipped editing actions. The resolution or status label uses only spare width. The viewport counts engine frames over the latest completed sampling interval of about half a second. Each update starts a new interval. Before the first full interval the readout uses the engine estimate, or a placeholder while unavailable. The rate measures editor frames across the host, independent of the number of windows or simulation ticks.

Click the FPS button to toggle **Frame Summary**. The card shows [summary rows](../../../../Engine/Source/Editor/LevelEditor/Private/Viewport/ViewportStatistics.h)
for frame interval, visibility and triangles. Changes in FPS must
leave the viewport image and its input coordinates stable.
The card overlays the top right of the scene without resizing the render
target. Pointer input over the card stays outside scene navigation, selection,
placement and embedded play. A small viewport suppresses the card until it
fits again. The expansion preference `SceneViewport.ShowStatistics` starts
off and never dirties a level or asset.

Choose **Details...** on the card or **Window > Rendering Diagnostics** in
Mona. The [optional Level panel](../Framework/WorkspaceFramework.md#level-surface-and-panel-lifetime)
opens in a separate window by default. Drag its tab to dock it manually.
Opening the panel again focuses the existing tab. It uses the [capture state and metrics](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/RenderingDiagnostics.cpp).

Rendering Diagnostics underlines the active **Overview**, **Scene** or
**Render Graph** tab. Within **Render Graph**, use the view selector to switch
between **Neighbors**, **Full graph**, **Passes** and **Resources**.
Overview leads with the toolbar's FPS sample, frame interval and main-pass
triangle count. Frame timing remains available when scene statistics are missing.
The timing column reports each measured duration in milliseconds. Hover a
phase name for its scope. Visibility shows the visible share when the
submitted primitive count is nonzero.

Overview and Scene place sections in two columns when space allows. Each
tab keeps its own expansion choices for the panel lifetime. Both sample viewport statistics and refresh their rows every 250 ms
while active, with an immediate refresh on page selection. Render Graph does
not request live scene statistics. Capture requests and completion remain
independent of the metric refresh interval.

Overview's Display and VSync section reports vertical synchronization and
links to Settings > Editor > Display, which controls the policy for all
editor-host windows, including newly created detached windows. The setting
defaults on and persists as `Display.VSyncEnabled` in `EditorHostSettings.yaml`.
Turning it off selects the throughput-oriented policy: Windows Vulkan prefers
Mailbox with FIFO fallback; other backends follow their native policy mapping.
A per-window actual-mode readout exposes the selected mode and synchronized fallback
instead of implying that the requested mode was selected. Changes apply at the
next window drawing boundary without replacing the RHI viewport object or
changing scene settings. Vulkan recreates its swapchain. Metal changes only
`displaySyncEnabled`, retaining an opaque layer and a fixed two-drawable pool;
see the [viewport presentation contract](../../../Runtime/Rendering/Pipeline/ViewportRendering.md#output-policies).

Overview reports the smoothed wall-clock frame interval and directly measured
main-thread elapsed times for four non-overlapping call ranges:

- `Engine tick`: `GEngine->Tick`, including editor/play world updates, before
  diagnostics, deferred work, async save polling, and asset compilation processing.
- `UI frame build` measures `FSlateApplication::PrepareSurfaces` before viewport
  redraw so scene submission observes current viewport sizes and visibility.
- `Scene submission`: `GEngine->RedrawViewports`, preparing scene views and
  queuing viewport render commands. Render-thread RDG construction, compilation,
  and execution are not measured by this main-thread range.
- `UI submission` measures `FSlateApplication::SubmitSurfaces` after scene
  submission and before the render-frame end command and frame sync.

These are elapsed times, including any waits or scheduling delays inside their
boundaries, not CPU utilization or render-thread/GPU execution times. They do
not partition the entire frame: event processing, deferred work, garbage
collection, begin/end render-frame command submission, and other loop overhead
are outside these four ranges. Skipped
phases contribute zero to the next smoothed sample rather than reusing an old
measurement. No frame-interval-minus-wait remainder is displayed.

The separate `Render sync wait` metric measures the end-of-frame sync call, a
pacing boundary that may include render-thread, RHI, GPU, Present, or VSync
backlog; it is not presented as pure VSync time. For captured graphs, Overview reports retained and declared pass counts,
resource and dependency counts, and compile and execution CPU times. All frame-timing values publish one synchronized
snapshot every half second while their underlying accumulators continue to
sample every frame. Scene owns feature breakdowns, and Render Graph provides
pass filtering, pass and resource inspection, and dependency visualization.

The [Mona browser](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MRenderingDiagnostics.cpp)
opens **Neighbors** on the pass with the most direct connections. Its left
column shows upstream passes in blue and its right column shows downstream
passes in green. **Full graph** and **Passes** share the selection. The pass list
uses declaration order. Filtering keeps matches and their direct neighbors
and selects the first match. An empty result clears pass details.

In **Full graph**, the [pass canvas](../../../../Engine/Source/Editor/LevelEditor/Private/Panels/MPassDiagram.cpp)
places each pass one column beyond its rightmost visible predecessor. Independent
passes can share a column. The canvas orders them by the average row of
their predecessors in the previous column to reduce crossings. Columns
describe dependencies, not GPU timing or concurrency. Blue node accents mark graphics, purple marks compute and green
marks copy. Arrows point downstream. Hover a pass for its type, declaration
number, input and output counts, and direct neighbor counts. Hover a wire
for its endpoints and dependency reasons. Hovering preserves the selection.

Both diagrams use the same line styles. The editor matches the captured
resource name and shared resource ID against each pass's declared accesses.

- **Data** (solid) connects a writer to a reader, including shader read-write access.
- **Write order** (dashed) connects successive writes. This includes writable
  attachments that load existing contents. The inspector marks these as
  **Write order (Load)**. A load can preserve or use previous pixels.
- **Other** (dotted) covers explicit dependencies and unclassified accesses.

When several resources connect the same pair, data takes precedence over
write order, then other. Hover the wire for the individual reasons. Line
styles describe declared accesses and cannot prove which pixels a shader uses.

In **Full graph**, enable **Data only** to hide write ordering and other
dependencies. The canvas recomputes columns using data links alone. The
selection and set of visible passes stay the same, even if a pass has no
remaining links. Tooltips and inspector links show only data reasons.
Capture totals still cover the entire frame. **Neighbors** and **Passes** show
all reasons. Returning to **Full graph** restores the checkbox setting.

Scroll to zoom at the pointer. Drag empty space or use the middle mouse button
to pan. Click or drag the overview strip to navigate wide graphs. Double-click
a pass to open **Neighbors**. **Fit** frames the current diagram. Wide graphs use taller
nodes so long names can wrap at word boundaries. Zooming out prioritizes the
last name segment over the pass type and number. At overview scale the canvas
can show only the declaration number or hide labels. Hover for the full name.

The left side handles browsing and selection. The **Inspector** on the
right shows one pass or resource. For a pass, click **Upstream** or
**Downstream** entries to navigate. Hover an entry for all dependency
reasons. **Inputs**, **Read / write** and **Outputs** list unique resources
for each access type. Expand **Binding details** for individual bindings,
subresource ranges and parameter paths.

Select a resource from a pass or **Resources** to inspect it across views.
In **Full graph**, the camera frames its users down to a minimum zoom for
legibility. Entering this view with a resource selected clears the pass filter.
The canvas, overview strip and inspector share access colors. Orange marks
writers, blue marks readers and purple marks passes that both read and write.
Unrelated passes and wires fade. **Data only** filters wires independently
of resource access. Hover a resource for its shape and unique writer and reader
counts. A read-write pass contributes to both counts.

Click a pass to inspect it. Click empty canvas space, press Escape with the
graph focused or use the pass name above the resource to return to the pass.
Dragging empty space pans without changing selection.

**Resources** lists all captured textures and buffers with dimensions or
byte sizes and allocation outcomes. Its name filter is independent of the
pass filter. Selecting a resource user from this list opens **Passes**.
Navigating to a pass outside the pass filter clears that filter.

Opening the panel without a capture requests the next frame once. If the
viewport is hidden, show it to let the request complete. Later captures
occur only through **Capture next frame**. An unavailable capture clears the
previous graph and inspector. Events from retired nodes cannot change the
current inspection.

## Related Documentation

- [Scene viewport navigation](../../Guides/SceneViewportNavigation.md)
- [Volumetric cloud authoring](VolumetricCloudAuthoring.md)
