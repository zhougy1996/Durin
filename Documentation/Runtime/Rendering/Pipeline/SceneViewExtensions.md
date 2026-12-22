# Scene View Extensions

Summary: Register rendering plugins, select view families and contribute RDG work.

Modules: Engine, Renderer

## Register and select

Use Engine's public `SceneViewExtension.h`. Keep the returned owner in the plugin
or subsystem. For example, an extension that targets viewport draws can ignore
thumbnails and other captures that have no viewport.

```cpp
class FViewportEffect final : public ISceneViewExtension
{
public:
    auto IsActiveThisFrame(const FSceneViewExtensionContext& Context) const -> bool override
    {
        return Context.Viewport != nullptr;
    }

    auto PrePostProcessPass_RenderThread(FRDGBuilder& Graph, const FSceneView& View,
        FRDGTextureRef Color, FRDGTextureRef Depth) -> FRDGTextureRef override
    {
        return AddMyEffectPass(Graph, View, Color, Depth);
    }
};
```

On the game thread, call `FSceneViewExtensions::NewExtension<FViewportEffect>()`
or supply an existing shared owner to `RegisterExtension`. Registration is weak
and idempotent by object identity. To stop selection immediately for future families,
call `UnregisterExtension` on the game thread. Submitted families retain strong
references. Before unloading plugin code, unregister, drain outstanding render work
and release any retained family snapshots and owners.

## Submission

[Viewport rendering](ViewportRendering.md) supplies the originating viewport during
game-thread selection. `BeginRenderingViewFamily` combines explicit
`Family.AddViewExtension` entries with live registrations, removes duplicates and
checks `IsActiveThisFrame` once per candidate. Higher priority runs first.
Ties preserve explicit insertion order followed by registration order. Registry
changes from callbacks affect later submissions.

`SetupViewFamily` configures render options before `SetupView` runs for each
camera. Setup precedes sealing and queue transfer. Keep matrices consistent
when changing a camera with a custom view-projection override. The context and
viewport are borrowed only during selection. Setup can overlap rendering of a
previous family, so avoid storing unsynchronized per-frame data on the extension.

For a direct render-thread draw, call `FSceneViewExtensions::SetupViewExtensions`
once on a fresh family on the game thread before transferring it for preparation
and drawing. A render-thread-only caller can attach explicit extensions in
execution order with `AddViewExtension`. Direct draws skip selection and setup.
Resource warmup does not invoke graph hooks.

## Graph authoring

Each hook runs on the render thread while building the family graph. Declare
resource dependencies through RDG. Callback order alone cannot keep an unused
pass alive. Texture handles belong to this graph. Respect each camera's active
rectangle because views can share attachments.

| Hook suffix omitted | Timing |
| --- | --- |
| `PreRenderViewFamily` | Once after output registration |
| `PreRenderView` | Before the view's base passes |
| `PostRenderBasePass` | When the view produced GBuffer attachments |
| `PrePostProcessPass` | Before post-process material and bloom, in priority order |
| `PreDisplay` | After pre-bloom materials and bloom setup, before display mapping and visualization selection |
| `PostRenderView` | After the view's display and editor assistance passes |
| `PostRenderViewFamily` | After all view output passes |

At `PreDisplay_RenderThread`, `FPreDisplayInputs` exposes depth, production
scene color and the pre-tonemap input. Return a pass handle to
require that pass to finish before display mapping. All returned handles become
dependencies of display. Return an empty handle when normal RDG dependencies suffice.

At `PrePostProcessPass_RenderThread`, return the input color to leave it unchanged. A replacement must be a shader-readable
scene-linear texture from the same graph with matching extent, format, dimension
and sample count. Each extension receives the preceding result. Debug displays
can select a different output. A failed view may skip later hooks, so release
resources through ownership rather than paired callbacks.
