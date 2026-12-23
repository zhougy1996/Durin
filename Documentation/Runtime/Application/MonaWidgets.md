# Mona Widgets

Summary: MonaCore retains widget geometry and logical paint output per surface and routes input through the same tree.

Modules: MonaCore, Mona

Last reviewed: 2026-12-22

## Ownership and window modes

An application-thread [FMonaWidgetRoot](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) holds one shared content widget. Panels own ordered children and compound widgets own one slot. Each [MWidget](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) tracks its parent weakly and its root separately. Detach before moving a subtree between roots. Internal child links survive detachment. A native window can be the root content but cannot occupy a child slot.

[MWindow](../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) accepts either a retained tree or a persistent immediate callback. Clear the current mode before switching. Immediate dispatch keeps the same closure alive through self-removal. The editor uses this path and `MViewport::DrawImmediate` for live previews. A root produces logical boxes and image references without starting an application, backend or GPU.

## Layout and publication

Call `SetSurface` with logical extent and positive pixels per logical unit. Measurement runs bottom-up and arrangement runs top-down. A collapsed subtree contributes no size, paint or hit entries. Effective clips intersect ancestor bounds and include minimum edges while excluding maximum edges. Picking searches in reverse paint order.

Use change-aware setters outside traversal. Size, tree, collapse or surface changes invalidate the whole root's layout and paint. Color changes invalidate paint alone. `Pick` and input dispatch refresh stale geometry without publishing paint. `Update` returns the same immutable snapshot while clean. `GetSnapshot` only reads the last publication. Snapshot reuse says nothing about GPU uploads or presentation.

Mounted containers with dynamic children update their child set after arrangement, outside tree traversal. The root repeats layout when those edits invalidate geometry. A fully clipped or collapsed container receives an empty clip even when an ancestor skips its arrangement.

`MListView` uses fixed row heights. Its generator should return a detached widget for each requested index, optionally rebinding the supplied recycled row. A rejected widget stops insertion at that edge. Only mounted rows count toward the realized range. A later layout can fill missing rows. Call `RefreshItems` after changing the data source. Hidden lists release rows on layout, including focus and capture, before any row is rebound.

## Native surfaces

[FMonaApplication](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) creates dedicated retained windows with `AddNativeWindow`. An external host can use `AddSurfaceWindow` with its own packet consumer. The application owns the surface and its root mounts the window. An existing immediate or direct scene target cannot be adopted. Registration precedes swapchain creation. Close cancels input and drops unsubmitted data before viewport retirement.

The platform sends logical client coordinates. Native roots use unit input scale. The [packet builder](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) applies framebuffer-to-client ratios independently on each axis. Clip edges are clamped and rounded to the nearest pixel before computing extents. UV origin is top left. The vertex stream uses normalized RGBA bytes with straight alpha. The shader multiplies sampled color by the tint. Texture and target formats govern sRGB conversion. Only adjacent quads with identical scissor, texture, text mask and receipt share a batch.

Before scene submission, resolve weak image sources from the retained paint list, including clean frames. Request the full arranged physical size for each visible image. Empty clips, absent textures and expired sources create no scene demand. The private renderer holds strong texture references in the queued packet and rotates vertex buffers per window across in-flight frames. After scene submission, consume each packet once. Reject stale dimensions. Only an advanced presentation serial acknowledges a consumed generation on that viewport.

Dedicated surfaces own keyboard and pointer input. Forward physical releases to game state and keep immediate handling on other windows. GLFW owns ordinary button capture. Unexpected Win32 capture loss cancels a still-captured gesture. Host focus loss, minimization and destruction also cancel interaction. The adapter routes left-button gestures, wheel events and keyboard input.

The `Mona.Surface` program is registered for Game and Editor. The authored host supplies shader preparation. Cooked hosts load the registered program directly from the shader library. Non-Shipping Launch accepts `DURIN_MONA_SAMPLE=1` for a companion window or `verify` for an additional native-only startup probe. Neither is enabled by default.

## Game viewport overlay

The [game layer host](../../../Engine/Source/Runtime/Engine/Private/Client/GameSurface.cpp)
mounts the local controller's optional tree in its own root. It follows the
main viewport, scene generation, native window, world and local controller.
The host reads the current pawn each frame and sends a value to the layer.
A clean root reuses its paint list. The [game window](../Rendering/Pipeline/ViewportRendering.md#game-window-path)
still needs a packet on each scene draw.

[Sandbox](../Gameplay/SandboxGameplay.md#standalone-mona-pilot) arranges the
HUD before a dimmer and a centered scroll box. Only the modal menu receives
pointer and keyboard dispatch. The host translates directional navigation
into focus traversal. It releases gameplay capture and cancels pending actions
when opening the menu. Physical releases still reach game input. Closing
restores the prior input policy. Retirement cancels interaction and removes
only a pause taken by this host. Queued packets own no gameplay objects.

## Common controls

[Common controls](../../../Engine/Source/Runtime/Mona/Public/Widgets/MControls.h) use UTF-8 captions. On Windows, [FMonaFontServices](../../../Engine/Source/Runtime/Mona/Private/Fonts/MonaFontServices.cpp) starts with the Mona application on its UI thread before RHI initialization. It requests a single-threaded COM apartment compatible with file dialogs and respects a host's existing apartment. It retains DirectWrite, WIC and single-threaded Direct2D factories and renders a temporary default-font character during loading. Shutdown closes windows first, releases factories on the same thread, then balances successful COM initialization. A standalone root outside that lifetime uses scoped resources.

MNumericDrag formats the value separately from the caption and units in FMonaNumber. It passes the complete line and the number's half-open UTF-8 byte range in `FMonaTextRun`. This keeps a single layout and baseline. Caption and unit strings supply their own spacing. Only digits within the marked range participate in digit substitution. Plain MLabel text has an empty range, including text that ends in a number.

For Segoe UI at size 16, the Windows UI thread keeps the latest immutable mask for up to 256 recent captions in insertion order. Numeric runs with a nonempty caption and at most 32 UTF-8 bytes are eligible, including runs with units. The entire label must match for reuse. Changing the number replaces the previous entry for that caption. Tint and padding are applied separately. A 192 × 32 mask limit bounds the cache to 6 MiB of pixel payload, excluding bookkeeping and references held by widgets or snapshots. Shutdown releases the cache.

On a miss DirectWrite shapes the label with system font fallback and reuses the default text format. Direct2D software rendering uses the same layout for grayscale coverage. Install Chinese fonts for Chinese text. The Windows UI thread reuses one 256 × 64 software target and brush for masks that fit. It clears the target before drawing and copies only the measured rectangle. A failed draw or copy discards the target. Larger masks and standalone roots use temporary exact-size targets.

For short ASCII numbers in Segoe UI at size 16, the Windows UI thread can reuse rasterized digit coverage for one layout at a time. DirectWrite measures the changed value on a full-label miss. Reuse requires the same surrounding text, digit positions, cluster advances and mask dimensions. Adjacent digits share antialiased edge pixels, so a strip crossing that edge is keyed by both digits. A miss uses normal rasterization and learns the missing strips. The cache admits at most 32 characters and a 192 × 32 mask. Its base and 17 slots per non-overlapping column bound pixel payload to 432 KiB, exclusive of metadata and allocator overhead. Application shutdown releases the cache.

Each label retains one immutable straight-alpha mask at logical resolution, bounded to 4096 by 1024 pixels. The renderer receives only coverage and reuses GPU textures while visible. Non-Windows text providers, editable text and glyph atlases remain outside this implementation.

Pass an FMonaStyle by value. Call SetStyle on the affected controls to propagate theme changes. Foreground, background, focus and pressed colors invalidate paint. Padding invalidates layout. Family, size or text changes discard the mask and invalidate layout. Equal values preserve the snapshot.

Use MScrollBox as a constrained vertical stack with direct rows. Wheel events bubble at the scroll limit. Tab and Shift+Tab traverse non-collapsed focusable widgets in tree order and reveal the corresponding row. MButton activates on release inside the visible clip or a fresh Enter or Space press. MNumericDrag supports the original bounded integer API and an FMonaNumber format with optional bounds, fractional step, display precision, caption and units. GetNumber and SetNumber preserve the underlying double independently of formatting. A numeric handler returns the accepted model value. Rejecting a proposal with an empty result ends the gesture and releases capture. The [Level Editor pilot](../../Editor/Architecture/LevelEditing/LevelEditorDetails.md#retained-component-pilot) supplies its own property adapter. Drag four logical units per step or press Left or Right. The first change emits Begin and Preview. An edited gesture ends with Commit or Cancel. Returning to the original value, Escape and ownership loss restore the original value. A click without movement emits nothing. SetValue synchronizes an idle control without emitting an edit.

In a non-Shipping Windows build, set `DURIN_MONA_SAMPLE=controls` to open **Mona Settings**. Change the preview size and opacity with the pointer and keyboard, cancel a drag, reset, then shrink the window to check scrolling and focus reveal. The preview is local to this sample. Its window follows approved host destruction and can be closed independently.

## Input and cancellation

Send physical pointer coordinates to `Dispatch`. Widgets receive logical coordinates. A captured pointer continues outside bounds. Key input starts at focus. Events bubble through weak parents until handled. Structural edits during dispatch are queued and validated when applied. A queued request can become invalid before it runs.

Replies request focus, capture or release. A normal pointer up releases capture silently. Detachment, collapse, host cancellation and root teardown clear affected owners before notifying them. Call `CancelInteraction` on host focus loss. A widget owning both devices can receive both loss notifications and must terminate its gesture once. The control decides whether Escape cancels. Editor adapters own transaction history.
