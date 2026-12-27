# Inspect viewport buffers

Summary: Compare scene channels, inspect source pixels and export full-resolution images in the Level viewport.

Last reviewed: 2026-12-27

## Select a channel

At the top left of the Mona Level viewport, click the current view mode
(usually **Lit / Solid**, or **Lit** in a narrow viewport). In the ImGui
viewport, click the half-shaded circle. In **Render Options**, open
**Buffer Visualization** and choose a channel or **Overview**.
In Mona, press **Esc** or click **Close** to return focus to the scene. The selection belongs to this viewport.
Use **Lit** and **Solid** for deferred channels. A magenta result
indicates a missing scene input. The label explains availability.

Overview has four rows and four columns. Empty slots show the original
scene. Hover a populated tile to highlight its border and double-click
to inspect it at full size. Choose **Return to Scene** in Render Options
to restore the previous view. Choosing Lit or Unlit also exits inspection.

## Read a pixel

Hold **Ctrl** and click inside a channel or tile, away from its border
and label. The readout under the channel name identifies the source
pixel, value, units, display range and frame. A tile reads the full-size
source. Scene Depth reports world units and normal channels report signed
world XYZ. The range controls adjust preview contrast. **Reset range**
restores [0, 1].

## Export

In the same submenu choose **Export display PNG** for the displayed
range and color conversion or **Export linear float PFM** for the
material's RGB values. Final Image already includes tone mapping and
enabled FXAA. Use Pre-Tonemap HDR Color when you need the earlier HDR
values. Normal and depth materials may encode values in their output
even when the pixel inspector displays decoded units.

Overview exports the populated slots in order as separate full-size
files. Labels and borders are excluded. The status line reports the
frame and destination under the launch directory's
`Saved/BufferVisualization`. Choose **Cancel capture** to stop a pending
request. For custom channels and cooked builds see the
[material registration and display rules](../../Runtime/Rendering/Materials/MaterialSceneInputs.md#independent-inspection-materials).
