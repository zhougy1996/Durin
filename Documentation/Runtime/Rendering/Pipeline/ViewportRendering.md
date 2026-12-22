# Viewport Rendering

Summary: Define window-backed viewports, render targets, presentation, resize recovery, and editor assistance rendering.

Modules: ApplicationCore, Engine, LevelEditor, MetalRHI, MonaCore, Mona, RenderCore, Renderer, RHI

This document explains how Durin connects Mona widgets, scene viewports, and RHI render targets for both standalone game windows and editor viewport panels.

## Mental Model

The viewport stack intentionally mirrors the broad Unreal Engine split between a widget-level viewport and an engine-level scene viewport:

- `MWindow` owns native window state and top-level widget content.
- `MViewport` is the widget-level viewport host.
- `FSceneViewport` is the engine-level viewport implementation.
- `DEngine::MainSceneViewport` owns the active scene viewport lifetime.
- `DEngine::RedrawViewports()` drives rendering for the active scene viewport.

Each logical scene viewport also owns an optional renderer view-state token.
Identity, transactional previous metadata, cuts, and shutdown ordering are
defined by [Persistent view state](../Scene/PersistentViewState.md).

`MWindow` does not own or expose a scene viewport. Offscreen widgets observe a
neutral `IViewportDisplaySource`; native windows are connected directly to an
Engine scene viewport by the runtime or editor composition owner.

The renderer's `BeginFrame_RenderThread` runs inside the active RHI frame before
views, even when no scene requires an update. It advances shared retirement and
preparation maintenance as well as world-driven sky work.

[Scene view extensions](SceneViewExtensions.md) can select a viewport or capture
and add work to its render graph. The game thread selects extensions before it seals the family.

The editor's main offscreen viewport submits an owning texture reference in
`FSceneViewFamily::RenderTarget` to `BeginRenderingViewFamily`. One queued draw
writes to the allocation selected for that UI frame. Its result observer publishes
requested diagnostics and records the produced scene generation before composition.
Window-backed viewports, auxiliary viewports and captures use `FViewFamilyOutput`
for render-thread output acquisition and completion. The views share a scene, render
options and output. `AddSceneView` constructs a view in the destination family from
`FSceneViewInitOptions`. Supply the camera's world-space location, view and
projection matrices, persistent view state and `UnconstrainedViewRect` in output
pixels. The constructor computes world-to-clip as projection times view. The family stores the initialized view
by value, so a queued copy or move preserves membership. A single view with a zero rectangle
fills the acquired target. Explicit rectangles must fit the target and be
disjoint. Persistent view identities must be distinct.
`CalcSceneViewFamily` adds the client's single camera to the destination family with the viewport's persistent view identity and the client's settings. A split-view client can override it to add multiple cameras. The level editor builds its projection and full view rectangle from the offscreen target's pixel extent. When the client yields the primary view during play, the engine supplies the active game camera.

Synchronous drawing and resource preparation take the same `FSceneViewFamily` and caller-supplied output texture. A single camera constructs a family from its scene and view initialization options. A capture can set `ViewProjectionMatrixOverride`
when it supplies its own world-to-clip transform. The editor's main offscreen viewport uses ordinary draw-time resource resolution. The renderer and RHI reuse material resources and pipeline states across frames; the persistent view state carries temporal history.

Both queued submission overloads seal each view's simple elements before transferring the family to the render thread. A directly invoked render-thread draw or resource warmup seals its private view copy, so the caller can continue editing its own family. Gizmo meshes travel in the view's separate overlay primitive array.

The render thread acquires the output once and executes one RDG for the family.
Every view in a family selects the same scene-color route. Solid Lit views
select deferred shading, and the other view modes select forward shading. A
family requesting both routes returns `InvalidOutput` before per-view resource
preparation. Forward draws within the
deferred route, including translucency, follow their existing pass contracts.
The family allocates one HDR scene-color texture and one depth texture at the
output extent. Forward and GBuffer passes load these attachments and draw in
the view's fitted rectangle. The family clears both attachments once and draws
rectangle clears for views with a different background color.
The family submits every deferred view's GBuffer base pass before the first
view's deferred lighting pass. After all views finish scene color, each view's
final post-process pass samples its rectangle and writes directly to the
corresponding rectangle on the shared output. The first view clears the output
attachment and subsequent views load it. Editor overlays bind the family depth
attachment directly.
Once the family graph is built, each view writes its own output rectangle.
A scene-color failure skips that view's display and overlays. Its pixels are
unspecified. A family with any completed view succeeds and can present.
If every view fails, the caller receives the first view's error. Family layout
and submission setup errors are reported before the graph runs.

For a partially rendered family, all-view statistics retain their indices, with default entries for skipped views. Primary-only statistics are empty when the primary view fails.

The output owner receives one completion and the requested statistics in view
order in `PerViewStatistics`. The viewport publishes statistics for the first (primary) view.
A requested `GraphCapture` describes the whole family, including all split views. Split-view pass
names carry a view index. The viewport diagnostics panel displays the first
view. Window presentation and its receipt follow completion. Scene lifetime must extend through queued rendering.

Interactive viewports and synchronous captures use the same draw path. Tests
can issue a stateless warmup draw before collecting the measured image.

## Ownership

`MViewport` stores a weak pointer to `IViewportDisplaySource`. It is a UI
consumer, not the lifetime owner of the Engine producer. It owns only the UI
backend registration for the currently published texture.

A visible image submission signals `OnDisplaySubmitted`. The Engine consumes
that demand once when submitting an offscreen scene. Hidden or clipped panels
retain their texture without continuously rendering a full scene. Window-backed
Game output and explicit candidate operations have their own submission owners.

Viewport submission captures the receipt and scene generation together before queueing rendering.
Switching directly between editor and play Worlds preserves the map generation.
Default views reset temporal history and get a fresh receipt. The submitted
receipt owns both completion and failure, so a late result cannot change the
new view's presentation state. An explicit preview keeps its own scene and
receipt across this switch.
Successful scene output records that generation in a neutral
`FViewportOutputReceipt`. UI submission snapshots observers without retaining an
Engine/World, and records only textures consumed by actual unclipped draw commands.
`EndDrawingViewportWithReceipts` observes the native presentation serial during
RHI command replay, on either side of Present. Recording EndDrawingViewport on
the render thread is not presentation success. A startup gate matches both the
operation generation and the current primary RHI viewport identity.

`FSceneViewport` is held by the engine through `DEngine::MainSceneViewport`. This keeps the scene viewport alive independently of transient widget references.

Editor-only secondary views can be registered through the engine's auxiliary scene viewport list. The main viewport remains the semantic owner of input, PIE destination switching, and active-camera fallback; auxiliary viewports render only when their own viewport client supplies a valid view.

The composition paths are:

- game and detached Play windows: `composition owner -> MWindow + FSceneViewport`
- editor and asset-preview panels: `composition owner -> MViewport + FSceneViewport`

`FSceneViewport` alone chooses window or offscreen output. Mona does not know
that policy and never branches on it.

### Renderer Ownership and Scene Vocabulary

`World` is Durin's high-level owner of actors, levels, components, and game
logic. The renderer-facing representation of that world remains `FSceneInterface` in
public contracts and `FScene` in the Renderer implementation. `FScene` owns
render-thread SceneInfo/SceneProxy pairs and authoritative typed views for
primitives, directional lights, and SkyBoxes; it is not a second gameplay
scene abstraction. See
[Renderer Scene Representation](../Scene/SceneRepresentation.md) for its identity,
ownership, and mutation contracts.

`FRendererModule` submits each view family over that scene through one
`FSceneRenderer`. Its preparation, feature
composition, and transient resources are owned by
[Renderer Frame Preparation](RendererFramePreparation.md); fixed non-Material
shader maps are owned by [Global Shaders](../Shaders/GlobalShaders.md).

GPU coordinate ownership is defined by [Camera relative rendering](../Scene/CameraRelativeRendering.md).

## Output Policies

Window-backed viewports render directly to the native window backbuffer. Render-target-backed viewports render into an offscreen texture that can later be shown by UI code.

`FRHIViewport::GetPresentationSerial()` is a thread-safe successful-presentation
counter belonging to one viewport generation. Vulkan advances it only for a
successful present outcome; Metal advances it after committing a drawable
presentation. A retained viewport and baseline can prove a later presentation
without depending on profiling state. It does not prove physical scanout, GPU
idle, or that a particular scene generation was included in the composed frame.

On Vulkan, `EViewportPresentationPolicy::FramePaced` selects FIFO; `BestEffort` prefers
Mailbox, then Immediate, then FIFO and bounds acquisition waits. `Unsynchronized`
uses Mailbox with FIFO fallback on Windows, avoiding Immediate for the editor's
VSync-off path. Other Vulkan platforms prefer Immediate, then Mailbox, then FIFO.
Blocking acquisition is retained in either case. Mailbox requests three swapchain
images, subject to surface limits; it does not add an engine FPS cap.
`FRHIViewport::RequestPresentationPolicy()` accepts a thread-safe request which
Vulkan applies at the next window drawing boundary using normal swapchain
recreation. `GetPresentMode()` publishes a thread-safe snapshot of the actual
selected mode, or Unavailable when no output exists. Unsupported backends retain
their creation policy and report Unavailable. Mona's optional application-thread
policy override covers existing and future windows; it leaves per-window defaults
in effect when unset. The editor control is defined by
[Viewport Rendering Diagnostics](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md).

VulkanRHI does not modify persistent GPU driver preferences. Windows/NVIDIA
native presentation can exhibit desktop input stalls; the evidence and optional
manual workaround are recorded in the
[native presentation investigation](../../../Investigations/NativeVulkanPresentationPacing.md).

Metal sets `CAMetalLayer.maximumDrawableCount=2` once at viewport creation and
preserves ApplicationCore's `opaque=true` layer contract for every presentation
policy. `FramePaced` sets `displaySyncEnabled=true` and publishes FIFO;
`Unsynchronized` and `BestEffort` set it false and publish Immediate. Policy
changes apply at the native drawing boundary and change only
`displaySyncEnabled`; they do not resize the drawable pool or recreate the
layer. Resize and viewport recreation retain the same two-drawable capacity.
This avoids the refresh-coupled drawable recycling observed with titled, opaque,
three-drawable windows on the qualified Mac. It does not guarantee a submission
rate above the display refresh rate on every workload or system. Diagnostic
evidence and the unresolved private display policy are recorded in the
[Metal drawable pacing investigation](../../../Investigations/MetalUnsynchronizedDrawablePacing.md).

Window resize follows a request/prepare boundary. Platform framebuffer callbacks
overwrite the window's latest pending extent without enqueueing RHI work. Immediately
before a scene or ImGui window submits its draw, `PrepareViewportForDraw()` consumes
that extent. When RenderThread is active, Mona drains previously accepted render
and RHI commands before calling the main-thread `RHIResizeViewport()` interface.
This keeps older ImGui draw snapshots paired with their original back buffer even
when a backend, such as Metal, replaces that buffer immediately. The barrier runs
only for a new extent; ordinary frames and duplicate sizes do not add a wait, and
no GPU-idle wait is added. `FSceneViewport::QueryPresentation(Generation, CompositionWindow)`
is the shared read-only application-thread query for Editor and Game. It returns
Pending for a zero/stale generation or an unpresented output, Failed for a current
render failure, and Presented only after receipt matching succeeds. Window-backed
output uses its bound window; offscreen output requires its composition window.
Internally, `FMonaRenderer::IsOutputPresented` matches the receipt against that
window's current RHI viewport; missing/removed mappings and replaced-view receipts
remain pending. Window-to-viewport lookup stays inside Mona. Polling does not
create a viewport, consume pending resize, change presentation policy, flush,
enqueue work or count as a successful presentation. Receipt polling never calls
`PrepareViewportForDraw()`. Intermediate native sizes do not accumulate as
render commands. Backend modules do not acquire
a RenderCore dependency for this ordering guarantee.

On Windows, the native move/resize modal loop continues to request engine frames on
its timer. Each modal continuation drains its render and RHI work before returning to
the window procedure, so the operating system cannot advance the surface extent while
Vulkan is still creating the swapchain for the current callback. Ordinary frames keep
the normal pipelined end-of-frame synchronization.

`FSceneViewport` exposes unambiguous Engine-owned factories:

- `CreateWindowBacked(FViewportClient*, std::shared_ptr<MWindow>)` creates a native-window viewport.
- `CreateOffscreen(FViewportClient*, FSceneInterface*)` creates an optional isolated-scene offscreen viewport.

## Scene View Settings

Output mode and scene-view policy have separate ownership. `FSceneViewport`
selects window-backed or render-target-backed output, while its
`FViewportClient` owns persistent shading, rasterization, and post-process
choices. When the engine builds an `FSceneView`, it copies those choices into
`FSceneView::Settings` before enqueueing the render command.

The renderer consumes only that immutable per-view snapshot. Settings are
grouped by feature ownership (`Mode`, `PostProcess`, `DirectionalShadow`, and
`AmbientOcclusion`) while the outer value remains the
single submission snapshot. Two viewports may therefore render the same
`FSceneInterface` with independent Lit/Unlit,
Solid/Wireframe, FXAA, and Off/HalfResolution/FullResolution GTAO choices, and
a later UI change cannot alter an
already-enqueued view. Renderer-global state remains limited to shared GPU
resources and size-keyed intermediate caches rather than semantic view policy.

### Primitive Draw Submission

Runtime, project, and editor producers submit bounded debug and visualization
geometry through Engine's `FPrimitiveDrawInterface`. `DrawLine`,
`DrawTranslucentLine`, `DrawPoint`, and `DrawSprite` copy world-space positions,
pixel styles, colors, UVs, depth priority, and a retained texture identity into
the current view. Calls are admitted only on the interface's creating thread.
Producers can append until the family is submitted. The queued view rejects
further PDI writes and retains no producer, Actor, Component, or temporary-memory pointer.

Each view owns its submission. It accepts at most 65,536 elements and 8 MiB of
copied payload, records rejected elements, and never shares elements with
another viewport. Renderer collection clips and expands the copied values into
immutable batches with a separate 32 MiB prepared-geometry limit. Producers
select only `World` or `Foreground` depth priority and opaque or translucent
submission; they do not select shaders, pipelines, or render passes.

`FPrimitiveDrawInterface` is an Engine/RenderCore boundary and has no editor
module dependency. The Renderer-private `FSimpleElementCollector` owns CPU
classification and geometry, while `FSimpleElementRenderer` owns Global Shader
refs, pipelines, dynamic upload buffers, drawing, invalidation, and release.
Procedural fullscreen Grid and solid Gizmo meshes remain specialized because
they are not simple line/point/sprite batches.

Editor control presentation is defined by
[Viewport Rendering Diagnostics](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md).

For the main scene viewport, a valid view supplied by its `FViewportClient`
still has first priority. If it supplies none, Engine resolves the active
World's local [PlayerController view target](../../World/LevelSystem.md#gameplay-roles-and-player-restart)
and uses that Actor's live `DCameraComponent`. If the resolved target has
no camera, Engine checks participating Levels for a primary `ACameraActor`
in World order, followed by the existing identity/no-camera behavior.
Auxiliary editor viewports remain explicit and never inherit this fallback.

Viewport policy and view-matrix ownership remain independent on the fallback
path. When a viewport client declines to build matrices, Engine retains that
client's complete `FSceneViewSettings` and combines them with the gameplay
camera. A null client alone selects default settings. This lets embedded PIE
keep the Level Editor viewport's diagnostic policy without letting its editor
camera override the runtime view.

All valid outputs use the production schedule defined by
[Renderer Frame Preparation](RendererFramePreparation.md#render-graph-frame-schedule).
[Scene Representation](../Scene/SceneRepresentation.md#sky-meshes) describes
sky meshes. [Material System](../Materials/MaterialSystem.md#environment-lighting)
owns the independent shared studio lighting environment.

Display mapping precedes editor assistance. Assistance loads preserved color
and depth, then draws Grid, X-Ray Gizmos, Foreground simple elements, visible
solid Gizmos, and World simple elements. XRay+Visible helpers submit a low-alpha
Foreground element before its matching World element. Only the final output
transitions to `Present` for windows or `ShaderReadOnly` offscreen.

## Game Window Path

[RHI Capabilities and Vulkan Startup](../RHI/RHICapabilitiesAndVulkanStartup.md)
defines device and queue selection. Launch initializes RHI, then creates the
hidden primary `MWindow`. `DGameEngine::Init()` creates the native viewport
before showing the window and creating a window-backed `FSceneViewport`.
The game renders directly to the native backbuffer and does not create an
`MViewport` or UI texture registration. Detached Play windows use the same
composition.

`DGameEngine::Start()` initializes project content and requests the default
map. Ordinary frames advance the request. Commit enables simulation and input.
If scene rendering is still waiting for resources after acquiring a native backbuffer,
Engine clears and presents that buffer so the swapchain image can be reused.
This loading frame records no scene-output receipt and cannot satisfy
`QueryPresentation()`. Game automation waits for the initial scene to present
before counting ticks or dispatching startup commands.

Flow:

```text
FEngineLoop::Init()
  initializes the platform and calls RHIInit()
  creates the hidden primary MWindow and native window
  starts the rendering thread and Mona rendering

DGameEngine::Init()
  creates the viewport for the primary window and shows it on success
  calls FSceneViewport::CreateWindowBacked(...)
  sets DEngine::MainSceneViewport

DGameEngine::Start()
  initializes project content and requests the default map

DEngine::RedrawViewports()
  updates FSceneViewport
  begins drawing the native viewport
  clears/renders the backbuffer
  optionally draws the game overlay on successful scene output
  presents through the RHI viewport
```

The [retained game overlay](../../Application/MonaWidgets.md#game-viewport-overlay)
shares the primary scene target. Its application-thread packet travels with
the view family output callback. After the scene transitions to Present,
`FinishWindowDraw` can reopen that same backbuffer with color attachment
read/write access and Load. The [Mona renderer](../../../../Engine/Source/Runtime/Mona/Private/Rendering/MonaSurfaceRenderer.cpp)
uses the acquired format and straight alpha, then restores Present. It never
acquires or presents an overlay window. Scene and overlay receipts share the
single viewport completion. Empty, retired or size-mismatched overlays leave
the scene eligible for presentation. Pending or failed scenes skip the overlay.

Mona passes a platform target to `RHICreateViewport` for every window.
On macOS ApplicationCore installs the shared `CAMetalLayer` on the AppKit
main thread. Vulkan creates a surface on the RHI execution thread and
checks the provisioned graphics queue against that surface. Metal validates
the native target and retains the layer for the lifetime of the viewport.

Mona registers a viewport only after successful creation. Permanent failure
of the main viewport fails game or editor initialization. Failure to open
a Play window leaves the existing viewport selected. A temporarily empty
Vulkan surface extent can retry on a subsequent draw. A missing Metal
drawable skips presentation without invalidating the viewport.

## Editor Viewport Path

`MLevelEditor` owns the Level Editor panel and creates an `MViewport` widget for the editor scene view.

The editor viewport is render-target-backed because it must be displayed inside an ImGui dockable panel rather than presented directly to a native window.

During Play, rendering destination and mouse ownership remain separate. Both
embedded and new-window Play assign exactly one native window as the Engine's
gameplay-input authority, but input stays disabled until a primary click on
the game surface captures that window. Capture uses the platform
`Captured` cursor mode, while ordinary ImGui cursor-shape updates skip only
that native window. `Escape`, focus loss, pause, stop, Play-window close, and
teardown restore `Free` mode synchronously before the window or Play world is
released. Focus restoration and resume require another click rather than
recapturing automatically.

Embedded PIE keeps the Level Editor viewport client as its render-policy owner;
settings changed during Play therefore remain on that viewport after Stop.
New-window PIE creates a lightweight session-owned viewport client, seeds it
from the previous editor viewport, and routes the Level Editor render controls
to that client while the window is active. The Play window's later changes are
discarded when it closes, and its viewport is released before its client.

Flow:

```text
MLevelEditor::Construct()
  creates MViewport
  calls FSceneViewport::CreateOffscreen(...)
  calls MViewport::SetDisplaySource(...)
  sets DEngine::MainSceneViewport

MLevelEditor::Draw()
  opens the Level Editor panel
  updates MViewport desired size from ImGui content region
  calls MViewport::Draw()

DEngine::RedrawViewports()
  updates FSceneViewport
  creates/resizes the offscreen render target when needed
  clears/renders the offscreen render target
  updates registered auxiliary scene viewports
  renders each valid auxiliary view into its own offscreen target

MViewport::Draw()
  converts the logical desired size using the current UI window's framebuffer scale
  publishes the resulting physical pixel size
  prepares and obtains the matching display texture
  updates UI-backend registration when texture identity changes
  draws the registered texture
```

For editor render-target viewports, `PrepareDisplay()` receives physical pixel
dimensions and sanitizes each dimension
to `max(8, ceil(value))`, retains that exact extent in `FSceneViewport`, and
synchronously creates or replaces the offscreen texture. `GetDisplayTexture()`
then exposes it. The UI frame is built before scene rendering commands are
enqueued, while ImGui samples the texture later in the same frame. Engine uses
the retained extent for view construction and rendering, so interactive resize
does not add a stale-size frame.

Offscreen texture creation and its initial transition execute together on the
render thread, after earlier immediate-command-list work such as ImGui buffer
uploads. On allocation or resize, a non-render-thread caller waits for a render
thread fence before publishing the texture; an unchanged extent does not wait.
This preserves same-frame sizing without a GPU-idle flush or concurrent access
to an open buffer lock on the immediate command list.

Each level editor viewport client registers an overlay extension for its own
viewport. At game-thread view setup it collects component visualizations, collision
debug geometry, selection bounds and gizmo primitives before sealing. Play cameras
and unrelated viewports skip this extension. Standalone camera queries without a
viewport collect overlays directly. Input uses the camera after navigation and the current panel extent. Hover and click reuse the visualization collector when its level, view-projection matrix and pixel rectangle match the input view. A camera move or resize rebuilds view-dependent hit geometry on demand. An active gizmo drag keeps its initial target and constraint and projects each new cursor position through the current input view.

### Viewport Rendering Statistics

Visibility statistics count primitives before pass expansion. Subtract
hidden and frustum-culled primitives from submitted primitives to obtain
`FrustumVisiblePrimitives`. Subtract `OcclusionCulledPrimitives` to obtain
`VisiblePrimitives`. Of these, `DrawRelevantPrimitives` counts main-pass
participants before material readiness, batching and instancing. A
shadow-only object can remain visible without contributing a receiver.

A family requests `None` (default), `PrimaryView`, or `AllViews` statistics. Each requested view produces one bounded `FSceneViewStatistics` value on success. Its visibility, mesh, shadow, and light
breakdowns are feature-owned subvalues. Renderer publishes them after
successful command recording. For a single view, the headline draw count
uses the immediate command list's draw delta over the invocation. For multiple
views, Renderer assigns a counter to each requested view across its base,
lighting and output stages. Shared family work stays outside those counters.
Pass names have no role in attribution. Immediate, parallel raster and owned
recorders contribute non-empty RHI draws, including indirect draws. Compute
dispatches and later ImGui work do not contribute. Mesh and shadow breakdown `DrawCalls` also count emitted native
submissions, rather than successful logical sources: 64 sources merged into one
command report one draw. Receiver counts already include GBuffer, forward
and sorted translucency and must not be added a second time. Shadow counts sum
native submissions across cascades. Successful source counts remain separate
Renderer diagnostics. Requesting a statistics output or installing a telemetry
observer enables detailed mesh pass collection for that invocation; ordinary
rendering without either request keeps only basic execution outcomes and counts.
Contact-shadow statistics carry the actual `Compute`, `Fragment`,
or inactive route so editor A/B controls cannot confuse a requested preference
with the producer that completed the view.

Headline triangles count selected main-pass static and spline
geometry once at the rendered LOD. Shadow triangle submissions remain
a separate field so changing shadow cascade count does not redefine scene
geometric complexity. Failed or incomplete renders do not publish partial
statistics.

The expanded statistics overlay and the visible diagnostics panel each request the primary view for the next submission and read the latest snapshot. Their requests coalesce on the owning viewport. Submissions without a UI request skip snapshot publication. Viewport submission consumes the statistics and graph capture requests independently and publishes each requested result on the owning viewport when the family completes.
The snapshot carries an availability flag and revision and is synchronized for
render-thread publication and UI-thread reads without flushing render commands.
Main, window-backed, and auxiliary viewports own independent snapshots; camera
preview rendering cannot overwrite the Level Editor main-view statistics.

Editor badge, panel, input exclusion, and capture controls are defined by
[Viewport Rendering Diagnostics](../../../Editor/Architecture/LevelEditing/ViewportRenderingDiagnostics.md).

Full graph inspection is explicitly sampled rather than copied every frame.
`FSceneViewport` carries each request atomically into the exact render
submission and publishes an immutable
owning `FRDGCapture` under a separate revision. Main, window-backed,
and auxiliary viewports therefore retain independent graph captures just as
they retain independent bounded statistics. A failed requested render
publishes an unavailable capture instead of retaining misleading stale data.

The Level Editor camera preview uses this auxiliary path. Selecting an actor with a camera component supplies a camera-backed `FViewportClient`; the resulting target follows the camera's reflected aspect-ratio mode and is drawn as a non-interactive overlay in the main scene panel. The preview stays dormant when no camera is selected, the panel is hidden, or PIE owns the active scene.

Camera aspect ratios support viewport-driven framing, common fixed presets, and a custom numeric ratio. Fixed ratios produce a centered content rectangle inside a mismatched output target. Each view clears its assigned `UnconstrainedViewRect`, including any bars. Projection, scene drawing and scissor setup use the fitted `ViewRect` in target pixels.

Scene cameras use reversed-Z for both perspective and orthographic projections.
The shared perspective builder uses a finite far plane. `FSceneView` carries validated near/far
distances explicitly. Reversed-Z scene depth clears to `0`; opaque and masked
geometry plus depth-tested editor assistance use `GreaterOrEqual`. Viewport
rays and CPU visibility tests use the same fixed near (1) and far (0)
endpoints. Directional-shadow caster views remain explicitly forward-Z,
clear to `1`, and compare with `Less`, so shadow bias and comparison sampling
are isolated from the main-scene migration.

Runtime Cameras serialize near/far clip in their reflected projection settings.
The Level Editor View menu exposes bounded clip controls per viewport. The
defaults are near `0.1` and far `500000`.

All viewport types share the same scene-color, material-pass, sky,
post-process, and editor-assistance contracts. Fixed-aspect views constrain
those operations to the fitted content rectangle and leave cleared bars
untouched. Detailed ownership is defined by
[HDR Scene Color and Display Mapping](HDRSceneColorAndDisplayMapping.md),
[Material System](../Materials/MaterialSystem.md), [Cube Textures](../../Assets/Families/CubeTextures.md),
[Editor Grid](../Features/EditorGrid.md), and
[Renderer Resource Recovery](RendererResourceRecovery.md).

Window-backed output finishes in Present. Render-target-backed output finishes
in ShaderReadOnly and is exposed to Mona through the viewport display-source
boundary without exposing intermediate scene targets.

## Recoverable Renderer Resources

Complete-or-null publication, explicit readiness, generation-scoped retry, device invalidation, development commands, and shutdown ownership
are defined by [Renderer Resource Recovery](RendererResourceRecovery.md).

## Interface Boundary

`MViewport` talks only to the MonaCore-owned `IViewportDisplaySource`, not to
`FSceneViewport`.

The neutral port contains only the widget-facing operations needed by Mona:

- `PrepareDisplay(const FVector2f&)`
- `GetDisplayTexture()`

MonaCore owns this contract. Engine and Mona both depend publicly on MonaCore;
Engine additionally depends privately on Mona for concrete application,
window, and window-backed presentation integration, while Mona never depends on
Engine. The port contains no World, Scene, viewport-client, editor, input,
window, or concrete widget vocabulary.

## UI Texture Registration

`FSceneViewport` owns RHI texture creation, replacement, and destruction but
never calls the UI backend. `MViewport` registers the first non-null published
texture and reuses that registration while both texture and backend identity
remain stable. Source replacement, source expiration, null publication, or
widget destruction unregisters the current texture once when its backend is
still active. A changed or unavailable backend is never called through a stale
pointer; its own shutdown owns any backend-internal cleanup.

## Resize Behavior

`MViewport::SetDesiredSize()` records the size requested by the widget layout.

For editor render-target viewports, `MViewport::Draw()` multiplies that size by
the active UI backend's current-window framebuffer scale before calling
`FSceneViewport::PrepareDisplay()`. `IMonaUIBackend::GetFramebufferScale()`
reports physical pixels per logical unit on each axis; MonaImGui reads the
current ImGui window's viewport density, including detached panels. Without
an active backend the widget uses a scale of one. Image layout and mouse
coordinates stay logical. Engine is the sole normalization owner and stores
the quantized pixel extent used by both view construction and texture allocation.
The Level Editor finalizes its render snapshot using this retained scene
viewport extent, while interaction matrices continue to use logical dimensions.

For game window viewports, `FSceneViewport::UpdateRHIViewport()` asks `FMonaRenderer` for the RHI viewport associated with the `MWindow`. Native window resize events are handled by `FMonaApplication` and the renderer.

Native window identity, Cocoa view/layer installation, and resize notification
remain owned by the main/UI side. Vulkan surface creation/destruction and
swapchain mutation are RHI-thread operations; on macOS they consume the
already-installed layer rather than calling GLFW's AppKit-mutating surface
helper from the RHI thread.
Viewport creation uses a synchronous executor operation. Resize retains its
main-to-render notification, then the render command synchronously marshals the
backend phase after all earlier recorded work; no game or rendering thread may
mutate the swapchain directly.

Windows native move and resize share the ApplicationCore modal-loop lifetime,
but pure movement prioritizes native message dispatch and does not run modal
continuation frames. DWM moves the last presented surface until the terminal
continuation after `WM_EXITSIZEMOVE`. Only framebuffer-size notifications
request viewport resize. Position-only messages update the cached window
position and never schedule swapchain work.
Resize requests retain only the latest non-zero extent, and each accepted
event-free continuation frame can consume that retained request at most once
when the viewport is acquired for drawing. The continuation requested after
`WM_EXITSIZEMOVE` observes the terminal framebuffer notification, so the final
extent is not stranded when the operating system releases its modal loop.
Temporarily unavailable or out-of-date output still skips only the affected
viewport; gameplay, UI, and unrelated viewport rendering continue.

Vulkan creates or replaces viewport output transactionally. A candidate owns
the new swapchain, images, image views, acquire and rendering-done semaphores,
present fences, and frame state until every required part succeeds. Only then
does the viewport atomically commit the candidate. Failure before native
swapchain creation may retain the old complete output when Vulkan still permits
its use. Failure after native replacement has retired that old output exposes an
explicitly unavailable viewport with no backbuffer.

When swapchain maintenance present fences are available and no acquired or
failed-to-enqueue frame remains, resize commits the new candidate without first
draining the graphics or present queue. The replaced swapchain, image views,
semaphores, fences, and frame state move together into a retired generation.
Each frame polls the generation's present fences and destroys it only after the
presentation engine releases every pending resource. Retired generations are
bounded; sustained resize waits for the oldest generation at the bound rather
than allowing unbounded presentation memory growth. Unsupported devices and
ambiguous acquire or failed-present states retain the synchronous idle fallback.

Each candidate first revalidates the startup-provisioned queue family against
its concrete surface, then queries one fresh capabilities/formats/present-modes
snapshot. A value-only selector chooses the format, policy-compatible present
mode, extent, image count, current transform, and a supported composite-alpha
mode (opaque, pre-multiplied, post-multiplied, then inherit). Color-attachment,
sampled, and transfer-destination image usages are all required by the existing
backbuffer contract. Empty query sets, unsupported required usage, invalid
extent/count ranges, or no supported alpha choice reject the candidate before
`vkCreateSwapchainKHR`; required usages are never silently dropped.

The published backbuffer format is derived from the actual selected swapchain
image format, which may differ from the caller's preferred format. Render-pass
and framebuffer views must use that published actual format. MonaImGui caches
one graphics pipeline per observed backbuffer format and creates its render-pass
layout from the same format; the Vulkan selector prefers either RGBA or BGRA
sRGB output before a linear fallback. Main and detached viewport qualification records public clear/present work in addition to
candidate failure, unavailable output, resize, recovery, and teardown.

The render thread receives a stable logical backbuffer for the published
swapchain and records image acquisition before its first use. RHI replay
selects the acquired image's existing native view and waits on the acquire
semaphore before rendering. Each direct-rendered swapchain prepares a 1×1
attachment for recorded work whose image becomes unavailable. The RHI thread
uses that attachment and skips presentation for the affected viewport.
Identical creation
failures are suppressed until resize, an out-of-date/suboptimal surface event,
an extent/fullscreen/present-mode change, or an explicit recreate/retry makes a
new attempt eligible. Successful recovery commits one complete output and emits
one recovery diagnostic. Device loss and unrecoverable surface/device failures
remain terminal rather than entering the swapchain retry state.

Viewport teardown waits only the affected swapchain to become idle, then
destroys that viewport's image views, rendering-done and acquire semaphores,
fences, swapchain, and surface on the RHI thread. It never forces a device-wide
deferred-deletion sweep. Device shutdown remains the only owner of a complete
immediate deletion-queue drain.

The lasting diagnostic, timing, snapshot, and cross-viewport conformance rules
are defined by [RHI Diagnostics and Conformance](../RHI/RHIDiagnosticsAndConformance.md).

## Related Code

- `Engine/Source/Runtime/Mona/Public/Widgets/MWindow.h`
- `Engine/Source/Runtime/MonaCore/Public/Rendering/ViewportDisplaySource.h`
- `Engine/Source/Runtime/Mona/Public/Widgets/MViewport.h`
- `Engine/Source/Runtime/Engine/Public/Client/SceneViewport.h`
- `Engine/Source/Runtime/Engine/Private/Engine/Engine.cpp`
- `Engine/Source/Runtime/Engine/Private/Engine/GameEngine.cpp`
- `Engine/Source/Editor/LevelEditor/Private/Panels/SceneViewportPanel.cpp`

## User Guide

- `Documentation/Editor/Guides/SceneViewportNavigation.md`
