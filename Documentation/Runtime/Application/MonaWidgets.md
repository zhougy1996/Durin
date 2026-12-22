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

## Native surfaces

[FMonaApplication](../../../Engine/Source/Runtime/Mona/Private/Application/MonaApplication.cpp) creates dedicated retained windows with `AddNativeWindow`. An external host can use `AddSurfaceWindow` with its own packet consumer. The application owns the surface and its root mounts the window. An existing immediate or direct scene target cannot be adopted. Registration precedes swapchain creation. Close cancels input and drops unsubmitted data before viewport retirement.

The platform sends logical client coordinates. Native roots use unit input scale. The [packet builder](../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurface.cpp) applies framebuffer-to-client ratios independently on each axis. Clip edges are clamped and rounded to the nearest pixel before computing extents. UV origin is top left. The vertex stream uses normalized RGBA bytes with straight alpha. The shader multiplies sampled color by the tint. Texture and target formats govern sRGB conversion. Only adjacent quads with identical scissor, texture and receipt share a batch.

Before scene submission, resolve weak image sources from the retained paint list, including clean frames. Request the full arranged physical size for each visible image. Empty clips, absent textures and expired sources create no scene demand. The private renderer holds strong texture references in the queued packet and rotates vertex buffers per window across in-flight frames. After scene submission, consume each packet once. Reject stale dimensions. Only an advanced presentation serial acknowledges a consumed generation on that viewport.

Dedicated surfaces own keyboard and pointer input. Forward physical releases to game state and keep immediate handling on other windows. GLFW owns ordinary button capture. Unexpected Win32 capture loss cancels a still-captured gesture. Host focus loss, minimization and destruction also cancel interaction. The initial adapter routes left-button gestures and keyboard events.

The `Mona.Surface` program is registered for Game and Editor. The authored host supplies shader preparation. Cooked hosts load the registered program directly from the shader library. Non-Shipping Launch accepts `DURIN_MONA_SAMPLE=1` for a companion window or `verify` for an additional native-only startup probe. Neither is enabled by default.

## Input and cancellation

Send physical pointer coordinates to `Dispatch`. Widgets receive logical coordinates. A captured pointer continues outside bounds. Key input starts at focus. Events bubble through weak parents until handled. Structural edits during dispatch are queued and validated when applied. A queued request can become invalid before it runs.

Replies request focus, capture or release. A normal pointer up releases capture silently. Detachment, collapse, host cancellation and root teardown clear affected owners before notifying them. Call `CancelInteraction` on host focus loss. A widget owning both devices can receive both loss notifications and must terminate its gesture once. The control decides whether Escape cancels. Editor adapters own transaction history.
